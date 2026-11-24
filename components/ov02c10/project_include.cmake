# Регистрация IPA JSON-конфига сенсора — аналог блока ov02c10 из
# project_include.cmake вендорской копии esp_cam_sensor 2.1.0.
if(CONFIG_CAMERA_OV02C10)
    if(CONFIG_CAMERA_OV02C10_DEFAULT_IPA_JSON_CONFIGURATION_FILE)
        if (CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
            idf_build_set_property(ESP_IPA_JSON_CONFIG_FILE_PATH "${COMPONENT_PATH}/cfg/ov02c10_default_p4_eco4.json" APPEND)
        else()
            idf_build_set_property(ESP_IPA_JSON_CONFIG_FILE_PATH "${COMPONENT_PATH}/cfg/ov02c10_default_p4_eco5.json" APPEND)
        endif()
    elseif(CONFIG_CAMERA_OV02C10_CUSTOMIZED_IPA_JSON_CONFIGURATION_FILE)
        idf_build_set_property(ESP_IPA_JSON_CONFIG_FILE_PATH ${CONFIG_CAMERA_OV02C10_CUSTOMIZED_IPA_JSON_CONFIGURATION_FILE_PATH} APPEND)
    endif()
endif()
