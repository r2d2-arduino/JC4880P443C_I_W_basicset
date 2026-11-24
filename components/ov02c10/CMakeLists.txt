# Драйвер сенсора OV02C10 (вендорский, для платы JC4880P443C).
#
# Выделен в самостоятельный компонент из пропатченной копии esp_cam_sensor 2.1.0:
# сам фреймворк esp_cam_sensor берётся из реестра (managed_components, транзитивно
# через espressif/esp_video ~2.1.0), а в git хранится только этот драйвер —
# в официальных версиях esp_cam_sensor (2.0.x ... 2.7.x) сенсора ov02c10 нет.
# Механика подключения повторяет esp_cam_sensor/CMakeLists.txt.

set(srcs "ov02c10.c")

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "private_include"
                       REQUIRES esp_cam_sensor)

# Автодетект: символ ov02c10_detect форсируется в линковку, чтобы дескриптор
# драйвера попал в секцию .esp_cam_sensor_detect_fn — её KEEP-фрагмент
# (linker.lf фреймворка, archive: *) подхватывает объекты любого компонента.
if(CONFIG_CAMERA_OV02C10_AUTO_DETECT_MIPI_INTERFACE_SENSOR OR CONFIG_CAMERA_OV02C10_AUTO_DETECT_DVP_INTERFACE_SENSOR)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ov02c10_detect")
endif()
