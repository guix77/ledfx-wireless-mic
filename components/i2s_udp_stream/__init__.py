import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.components.esp32 import include_builtin_idf_component

i2s_udp_ns = cg.esphome_ns.namespace("i2s_udp")
I2SUdpStream = i2s_udp_ns.class_("I2SUdpStream", cg.Component)

CONFIG_SCHEMA = cv.Schema({
    cv.GenerateID(): cv.declare_id(I2SUdpStream),
    cv.Required("sck_pin"):                          cv.positive_int,
    cv.Required("ws_pin"):                           cv.positive_int,
    cv.Required("sd_pin"):                           cv.positive_int,
    cv.Required("target_ip"):                        cv.string,
    cv.Optional("target_port",  default=12345):      cv.port,
    cv.Optional("sample_rate",  default=48000):      cv.positive_int,
    cv.Optional("buffer_size",  default=1024):       cv.positive_int,
}).extend(cv.COMPONENT_SCHEMA)

async def to_code(config):
    # CRITICAL: esp_driver_i2s is excluded by default in ESPHome esp-idf builds.
    # Without this, the linker fails with "undefined reference to i2s_new_channel".
    include_builtin_idf_component("esp_driver_i2s")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config["sck_pin"], config["ws_pin"], config["sd_pin"]))
    cg.add(var.set_target(config["target_ip"], config["target_port"]))
    cg.add(var.set_sample_rate(config["sample_rate"]))
    cg.add(var.set_buffer_size(config["buffer_size"]))
