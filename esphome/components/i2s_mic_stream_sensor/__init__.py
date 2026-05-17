import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.components.esp32 import include_builtin_idf_component
from esphome.components import number, binary_sensor

i2s_mic_stream_sensor_ns = cg.esphome_ns.namespace("i2s_mic_stream_sensor")
I2SMicStreamSensor = i2s_mic_stream_sensor_ns.class_("I2SMicStreamSensor", cg.Component)

CONFIG_SCHEMA = cv.Schema({
    cv.GenerateID(): cv.declare_id(I2SMicStreamSensor),
    cv.Required("sck_pin"):                          cv.positive_int,
    cv.Required("ws_pin"):                           cv.positive_int,
    cv.Required("sd_pin"):                           cv.positive_int,
    cv.Required("target_ip"):                        cv.string,
    cv.Optional("target_port",  default=12345):      cv.port,
    cv.Optional("sample_rate",  default=48000):      cv.positive_int,
    cv.Optional("buffer_size",  default=1024):       cv.positive_int,
    cv.Optional("sound_threshold_id"): cv.use_id(number.Number),
    cv.Optional("sound_on_delay_id"):  cv.use_id(number.Number),
    cv.Optional("sound_off_delay_id"): cv.use_id(number.Number),
    cv.Optional("sound_detected_id"):  cv.use_id(binary_sensor.BinarySensor),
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

    if "sound_threshold_id" in config:
        n = await cg.get_variable(config["sound_threshold_id"])
        cg.add(var.set_sound_threshold_number(n))

    if "sound_on_delay_id" in config:
        n = await cg.get_variable(config["sound_on_delay_id"])
        cg.add(var.set_sound_on_delay_number(n))

    if "sound_off_delay_id" in config:
        n = await cg.get_variable(config["sound_off_delay_id"])
        cg.add(var.set_sound_off_delay_number(n))

    if "sound_detected_id" in config:
        sens = await cg.get_variable(config["sound_detected_id"])
        cg.add(var.set_sound_sensor(sens))
