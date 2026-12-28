"""Live camera video for the ESP32-P4: ELV1 decoder, drawn straight into the frame buffer of a MIPI DSI display."""
import esphome.codegen as cg
from esphome.components import display
from esphome.components.esp32 import VARIANT_ESP32P4, include_builtin_idf_component, only_on_variant
import esphome.config_validation as cv
from esphome.const import CONF_DISPLAY_ID, CONF_ID, CONF_PORT, CONF_ROTATION

CODEOWNERS = ["@mb26-dev"]
DEPENDENCIES = ["esp32", "display", "network"]

CONF_ALLOW_FROM = "allow_from"
CONF_TILES = "tiles"
CONF_TILE_SIZE = "tile_size"
CONF_FULL_POSITION = "full_position"
CONF_SHOW_ON_START = "show_on_start"
CONF_CAMERA = "camera"
CONF_X = "x"
CONF_Y = "y"
CONF_WIDTH = "width"
CONF_HEIGHT = "height"

ns = cg.esphome_ns.namespace("p4_live_video")
MipiDsi = cg.esphome_ns.namespace("mipi_dsi").class_("MipiDsi", display.Display, cg.Component)
P4LiveVideo = ns.class_("P4LiveVideo", cg.Component)


def _multiple_of_16(value):
    value = cv.int_range(min=64, max=1280)(value)
    if value % 16:
        raise cv.Invalid("must be a multiple of 16")
    return value


def _tile_size(value):
    if value[CONF_WIDTH] * value[CONF_HEIGHT] > 1280 * 192:
        raise cv.Invalid("a tile may have at most 245760 pixels, for example 640 x 384")
    return value


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(P4LiveVideo),
            cv.GenerateID(CONF_DISPLAY_ID): cv.use_id(MipiDsi),
            cv.Optional(CONF_PORT, default=8081): cv.port,
            cv.Optional(CONF_ALLOW_FROM): cv.ipv4address,
            cv.Optional(CONF_ROTATION, default=0): cv.one_of(0, 90, 180, 270, int=True),
            cv.Optional(CONF_TILE_SIZE, default={CONF_WIDTH: 624, CONF_HEIGHT: 352}): cv.All(
                cv.Schema({cv.Required(CONF_WIDTH): _multiple_of_16, cv.Required(CONF_HEIGHT): _multiple_of_16}), _tile_size
            ),
            cv.Optional(CONF_TILES, default=[]): cv.All(
                cv.ensure_list(
                    {
                        cv.Required(CONF_CAMERA): cv.int_range(min=0, max=99),
                        cv.Required(CONF_X): cv.positive_int,
                        cv.Required(CONF_Y): cv.positive_int,
                    }
                ),
                cv.Length(max=4),
            ),
            cv.Optional(CONF_FULL_POSITION, default={CONF_X: 0, CONF_Y: 0}): cv.Schema(
                {cv.Required(CONF_X): cv.positive_int, cv.Required(CONF_Y): cv.positive_int}
            ),
            cv.Optional(CONF_SHOW_ON_START, default=True): cv.boolean,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    only_on_variant(supported=[VARIANT_ESP32P4]),
)


async def to_code(config):
    for name in ("esp_driver_ppa", "esp_lcd", "esp_mm"):
        include_builtin_idf_component(name)
    size = config[CONF_TILE_SIZE]
    cg.add_build_flag(f"-DP4_LIVE_VIDEO_TILE_W={size[CONF_WIDTH]}")
    cg.add_build_flag(f"-DP4_LIVE_VIDEO_TILE_H={size[CONF_HEIGHT]}")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_display(await cg.get_variable(config[CONF_DISPLAY_ID])))
    cg.add(var.set_port(config[CONF_PORT]))
    if CONF_ALLOW_FROM in config:
        cg.add(var.set_allow_from(str(config[CONF_ALLOW_FROM])))
    cg.add(var.set_rotation(config[CONF_ROTATION]))
    for tile in config[CONF_TILES]:
        cg.add(var.add_tile(tile[CONF_CAMERA], tile[CONF_X], tile[CONF_Y]))
    cg.add(var.set_full_position(config[CONF_FULL_POSITION][CONF_X], config[CONF_FULL_POSITION][CONF_Y]))
    cg.add(var.set_start_with_tiles(config[CONF_SHOW_ON_START]))
