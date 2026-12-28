# The encoder is fast because of the vector units of your CPU, so build it on the machine that runs it.
ARCH ?= native
p4cam: p4cam.cpp elvenc.cpp cost.inc elv.h elv_dec.h tables.inc
	$(CXX) -std=c++17 -O3 -march=$(ARCH) -ffast-math -w -o $@ p4cam.cpp -lpthread

install: p4cam
	install -m 755 p4cam /usr/local/bin/p4cam
	test -e /etc/p4cam.conf || install -m 600 p4cam.example.conf /etc/p4cam.conf
	install -m 644 p4cam.service /etc/systemd/system/p4cam.service
	systemctl daemon-reload

clean:
	rm -f p4cam

.PHONY: install clean
