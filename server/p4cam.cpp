// p4cam: live camera pictures for an ESP32-P4 display, as ELV video (codec: https://github.com/emresurucu/ELV1, MIT).
// Connects to the panel, waits for "start this camera", reads the camera through ffmpeg and sends only what changed.
// Nothing runs while no camera page is open.
//
//   p4cam <config>      config: key = value, see p4cam.example.conf
//
// Panel -> here, 4 bytes:  'S' slot cam kind   start (kind 0 = tile, 1 = full screen)
//                          'X' slot 0 0        stop
//                          'A' slot 0 0        one picture was shown, the next may be sent
//                          'K' slot 0 0        picture damaged, send a complete one
// Here -> panel: 'V' slot cam strip, length (32 bit, little-endian), ELV frame (10 byte header + data)
// The full picture travels as four strips, each is a video of its own. So four cores can work on it here and two in the panel.
#define main elv_main
#include "elvenc.cpp"
#undef main
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <atomic>
#include <cstdarg>
#include <unistd.h>
#include <chrono>
#include <map>
#include <string>

typedef std::chrono::steady_clock Clock;
static std::map<std::string, std::string> conf;
static double num(const char* key, double def) { auto it = conf.find(key); return it == conf.end() ? def : atof(it->second.c_str()); }
static void say(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); fflush(stdout); }

static int sock = -1;
static std::mutex send_lock;
static bool send_all(const u8* b, size_t n) {
  while (n) { ssize_t k = send(sock, b, n, MSG_NOSIGNAL); if (k <= 0) return false; b += k; n -= k; }
  return true;
}

// One picture position on the panel (four tiles, one full screen)
struct Slot {
  int slot = 0, cam = -1, kind = 0;
  std::atomic<bool> run{false}, key{true};
  std::atomic<int> flying{0};       // sent, not shown yet
  std::thread reader, coder;
  std::atomic<pid_t> pid{0};
  int fd = -1;
  std::string source;
  int W = 0, H = 0;
  std::mutex lock;
  std::condition_variable fresh;
  PicturePtr newest;                // the newest camera picture, older ones are dropped
  double fps = 15;
  int number = 0;                   // of the picture, goes on when a camera starts again

  void start(int c, int k) {
    stop();
    cam = c; kind = k; key = true; flying = 0; newest = nullptr;
    const std::string pre = k ? "full" : "tile";
    auto it = conf.find(pre + "." + std::to_string(c));
    if (it == conf.end()) { say("slot %d: no source for camera %d", slot, c); return; }
    W = k ? 1280 : num("tile.width", 624); H = k ? 720 : num("tile.height", 352); fps = num((pre + ".fps").c_str(), 15);
    source = it->second; run = true;
    reader = std::thread([this] { while (run) { if (open_camera()) read_loop(); for (int i = 0; run && i < 30; i++) usleep(100000); } });   // a camera that went away is tried again
    coder = std::thread([this] { code_loop(); });
    say("slot %d: camera %d %dx%d", slot, c, W, H);   // the address may hold a password, so it stays out of the log
  }

  // A source is a stream name in go2rtc, an address ffmpeg can read (rtsp://...), or a file, which plays in a loop
  bool open_camera() {
    int p[2]; if (pipe2(p, O_CLOEXEC)) return false;
    const bool file = source[0] == '/', direct = file || source.find("://") != std::string::npos;
    const std::string url = direct ? source : conf["go2rtc"] + "/api/stream.mp4?src=" + source + "&video=h265&video=h264";
    char vf[200]; snprintf(vf, sizeof vf, "fps=%g,scale=%d:%d:flags=bilinear:out_color_matrix=bt601:out_range=tv,format=yuv420p", fps, W, H);
    vector<const char*> a = {"ffmpeg", "-nostdin", "-v", "error", "-threads", kind ? "3" : "1"};
    if (file) for (auto o : {"-re", "-stream_loop", "-1"}) a.push_back(o);
    else for (auto o : {"-fflags", "nobuffer", "-flags", "low_delay", "-analyzeduration", "500000", "-probesize", "200000"}) a.push_back(o);
    if (source.compare(0, 7, "rtsp://") == 0) for (auto o : {"-rtsp_transport", "tcp"}) a.push_back(o);
    for (auto o : {"-i", url.c_str(), "-an", "-vf", (const char*)vf, "-fps_mode", "passthrough", "-f", "rawvideo", "-"}) a.push_back(o);
    a.push_back(nullptr);
    const pid_t child = fork();
    if (child == 0) {
      dup2(p[1], 1); int nul = open("/dev/null", O_RDWR); dup2(nul, 0); dup2(nul, 2);
      execvp("ffmpeg", (char* const*)a.data());
      _exit(127);
    }
    close(p[1]); fd = p[0]; pid = child;
    if (!run) kill(child, SIGKILL);
    return child > 0;
  }

  void stop() {
    if (!run && !reader.joinable()) return;
    run = false;
    if (const pid_t child = pid) kill(child, SIGKILL);
    fresh.notify_all();
    if (reader.joinable()) reader.join();
    if (coder.joinable()) coder.join();
    cam = -1;
  }

  void read_loop() {
    const size_t bytes = size_t(W) * H * 3 / 2;
    for (bool ok = true; ok && run;) {
      auto p = std::make_shared<Picture>(); p->alloc(W, H);
      size_t got = 0;
      while (got < bytes) { ssize_t k = read(fd, p->pixels.data() + got, bytes - got); if (k <= 0) { ok = false; break; } got += k; }
      if (!ok) break;
      std::lock_guard<std::mutex> g(lock); newest = p; fresh.notify_all();
    }
    if (run) say("slot %d: camera %d gives no picture, trying again", slot, cam);
    const pid_t child = pid.exchange(0);
    kill(child, SIGKILL); waitpid(child, nullptr, 0); close(fd); fd = -1;
  }

  // One strip, or the whole tile
  struct Part {
    int y = 0, h = 0, strength = 0, still = 0;
    CodecState state;
    PicturePtr before;
    vector<u8> out;                 // ready to send
  };

  static void code_part(Part& part, const Picture& whole, int slot, int cam, int index, int t, int number, int qp, float still_limit) {
    const int W = whole.W, h = part.h;
    PicturePtr p = std::make_shared<Picture>(); p->alloc(W, h);
    memcpy(p->plane(0), whole.pixels.data() + part.y * W, W * h);
    for (int c = 0; c < 2; c++) memcpy(p->plane(1 + c), whole.pixels.data() + W * whole.H + c * W * whole.H / 4 + part.y / 2 * (W / 2), W * h / 4);
    p->build_low_res();
    const int store = t % 3, ref = (t + 2) % 3;   // the panel keeps three pictures; one reference is enough and twice as fast as two
    FrameEncoder e(part.state, *p);
    e.cycle_weight = opt.cycle_weight; e.still_limit = still_limit; e.last_strength = part.strength;
    if (t) e.lazy[0] = part.before.get();
    auto f = e.encode(t ? FRAME_P : FRAME_I, qp + (t ? 0 : opt.qp_offset_i), t ? ref : 0, t ? ref : 0, store, number);
    part.strength = f.deblock; part.before = p; part.still += e.still_count;
    const uint32_t size = f.payload.size(), all = size + HDR;
    const u8 head[18] = {'V', u8(slot), u8(cam), u8(index), u8(all), u8(all >> 8), u8(all >> 16), 0,
                         u8(size), u8(size >> 8), u8(size >> 16), u8(f.type | f.deblock << 2), u8(f.qp), u8(f.refs[0] | f.refs[1] << 4), u8(f.store), u8(number), u8(number >> 8), u8(number >> 16)};
    part.out.assign(head, head + 18); part.out.insert(part.out.end(), f.payload.begin(), f.payload.end());
  }

  void code_loop() {
    static const int STRIP[5] = {0, 192, 368, 544, 720};
    const int count = kind ? 4 : 1;
    Part parts[4];
    for (int i = 0; i < count; i++) {
      Part& q = parts[i];
      q.y = kind ? STRIP[i] : 0; q.h = kind ? STRIP[i + 1] - STRIP[i] : H;
      q.state.W = W; q.state.H = q.h; q.state.mbw = W / 16; q.state.mbh = q.h / 16;
    }
    const int qp = num(kind ? "full.quality" : "tile.quality", 26), window = 3;   // pictures on their way; the display keeps three, so never more
    const float limit = num(kind ? "full.still" : "tile.still", 25);
    int t = 0, n = 0; size_t sent = 0; double busy = 0; auto from = Clock::now();
    while (run) {
      PicturePtr p;
      { std::unique_lock<std::mutex> g(lock); fresh.wait_for(g, std::chrono::milliseconds(200), [&] { return !run || (newest && flying < window); }); if (!run) return; if (!newest || flying >= window) continue; p = std::move(newest); newest = nullptr; }
      const auto a = Clock::now();
      if (key.exchange(false)) { t = 0; number = ((number >> 16) + 1) << 16 & 0xffffff; }
      if (count == 1) code_part(parts[0], *p, slot, cam, 0, t, number, qp, limit);
      else { std::thread w[4]; for (int i = 0; i < count; i++) w[i] = std::thread([&, i] { code_part(parts[i], *p, slot, cam, i, t, number, qp, limit); }); for (auto& k : w) if (k.joinable()) k.join(); }
      busy += std::chrono::duration<double>(Clock::now() - a).count();
      flying++;
      { std::lock_guard<std::mutex> g(send_lock); if (!run) return; for (int i = 0; i < count; i++) { if (!send_all(parts[i].out.data(), parts[i].out.size())) { run = false; shutdown(sock, SHUT_RDWR); return; } sent += parts[i].out.size(); } }
      t++; n++; number = (number + 1) & 0xffffff;
      const double dt = std::chrono::duration<double>(Clock::now() - from).count();
      if (dt >= 10) { int still = 0; for (auto& q : parts) { still += q.still; q.still = 0; } say("slot %d: camera %d %.1f pictures/s, %.0f kbit/s, %.1f ms each, %.0f%% unchanged", slot, cam, n / dt, sent * 8 / dt / 1000, busy * 1000 / n, 100. * still / n / (W * H / 256)); n = 0; sent = 0; busy = 0; from = Clock::now(); }
    }
  }
};

int main(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  FILE* f = fopen(argc > 1 ? argv[1] : "/etc/p4cam.conf", "r"); if (!f) { say("no config"); return 1; }
  char line[600], k[100], v[500];
  while (fgets(line, sizeof line, f)) if (line[0] != '#' && sscanf(line, " %99[^= ] = %499s", k, v) == 2) conf[k] = v;
  fclose(f);
  SIMD = false; cost_model = SCALAR;           // the P4 runs the plain C++ decoder
  opt.tick_cycles = 1e12; opt.cycle_weight = num("cycle_weight", 2);
  init_tables();
  static Slot slots[5]; for (int i = 0; i < 5; i++) slots[i].slot = i;
  bool told = false;
  for (;;) {
    sock = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(int(num("port", 8081))); inet_pton(AF_INET, conf["panel"].c_str(), &a.sin_addr);
    timeval tv{5, 0}; setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(sock, (sockaddr*)&a, sizeof a) == 0) {
      say("panel connected"); told = false;
      int one = 1, idle = 20, every = 5, count = 3; setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
      setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one); setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle); setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every); setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof count);
      tv.tv_sec = 15; setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
      u8 c[4];
      while (recv(sock, c, 4, MSG_WAITALL) == 4) {
        if (c[1] > 4) break;
        Slot& s = slots[c[1]];
        if (c[0] == 'S') s.start(c[2], c[3]);
        else if (c[0] == 'X') s.stop();
        else if (c[0] == 'A') { if (s.flying > 0) s.flying--; s.fresh.notify_all(); }
        else if (c[0] == 'K') { s.key = true; s.flying = 0; s.fresh.notify_all(); }
      }
      say("panel gone");
      shutdown(sock, SHUT_RDWR); for (auto& s : slots) s.stop();
    } else if (!told) { say("panel not reachable, trying again"); told = true; }
    close(sock); sleep(3);
  }
}
