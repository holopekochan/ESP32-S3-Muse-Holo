# SPDX-License-Identifier: Apache-2.0
# esp32-camera 2.2.0 drops two initialization errors on the S3. Build corrected
# copies for the GOOUUU board, leaving the component manager's files intact.
if(NOT CONFIG_MUSE_GOOUUU_CAMERA)
    return()
endif()

idf_component_get_property(camera_lib espressif__esp32-camera COMPONENT_LIB)
idf_component_get_property(camera_dir espressif__esp32-camera COMPONENT_DIR)
get_target_property(camera_sources ${camera_lib} SOURCES)

function(muse_camera_fix_source relative expected_sha)
    set(original "${camera_dir}/${relative}")
    file(SHA256 "${original}" actual_sha)
    if(NOT actual_sha STREQUAL expected_sha)
        message(FATAL_ERROR "Recheck the esp32-camera 2.2.0 failure handling in ${relative}: upstream source changed.")
    endif()
    file(READ "${original}" code)
    if(relative STREQUAL "target/esp32s3/ll_cam.c")
        # cam_init owns the heap object. Before GDMA allocation/ID succeeds,
        # cam_stop would touch RX channel 0 (possibly SPI or the microphone).
        # ll_cam_deinit releases only a channel handle we actually acquired and
        # turns off the LCD_CAM clock; cam_init then frees its object.
        foreach(error "Can't find available GDMA channel" "Can't get GDMA channel number")
            string(REPLACE "        cam_deinit();\n        ESP_LOGE(TAG, \"${error}\");"
                           "        ll_cam_deinit(cam);\n        ESP_LOGE(TAG, \"${error}\");" code "${code}")
        endforeach()
    else()
        # config must unwind and tell the caller when no worker could start.
        string(REPLACE "#if CONFIG_CAMERA_CORE0\n    xTaskCreate" "    BaseType_t created;\n#if CONFIG_CAMERA_CORE0\n    xTaskCreate" code "${code}")
        string(REGEX REPLACE "\n    (xTaskCreate(PinnedToCore)?\\(cam_task,)" "\n    created = \\1" code "${code}")
        set(check [=[    if (created != pdPASS) {
        ESP_LOGE(TAG, "camera task creation failed");
        cam_deinit();
        return ESP_ERR_NO_MEM;
    }

]=])
        string(REPLACE "    ESP_LOGI(TAG, \"cam config ok\");" "${check}    ESP_LOGI(TAG, \"cam config ok\");" code "${code}")
    endif()

    set(fixed "${CMAKE_BINARY_DIR}/esp_camera_s3_fix/${relative}")
    set(previous "")
    if(EXISTS "${fixed}")
        file(READ "${fixed}" previous)
    endif()
    if(NOT previous STREQUAL code)
        file(WRITE "${fixed}" "${code}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    set(sources "")
    set(replaced 0)
    foreach(src IN LISTS camera_sources)
        if(src STREQUAL relative OR src STREQUAL original)
            list(APPEND sources "${fixed}")
            math(EXPR replaced "${replaced} + 1")
        else()
            list(APPEND sources "${src}")
        endif()
    endforeach()
    if(NOT replaced EQUAL 1)
        message(FATAL_ERROR "Expected exactly one ${relative} in ${camera_lib}, found ${replaced}")
    endif()
    set(camera_sources "${sources}" PARENT_SCOPE)
endfunction()

muse_camera_fix_source("target/esp32s3/ll_cam.c" "ffb80a8fd4d2dce247bbf6e2101ccfa23c4bf1770de7f0804b8ffe5a8634796f")
muse_camera_fix_source("driver/cam_hal.c" "1552a0fc1f0b4c1e795b8e6d779e97d7a66e6d517ab654389e4faf1cbff744fa")
set_property(TARGET ${camera_lib} PROPERTY SOURCES ${camera_sources})
