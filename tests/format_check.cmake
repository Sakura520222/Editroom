string(RANDOM LENGTH 12 suffix)
set(dir "${CMAKE_CURRENT_BINARY_DIR}/format-check-test-${suffix}")
file(MAKE_DIRECTORY "${dir}")

execute_process(COMMAND "${FFMPEG_PROGRAM}" -v error
    -f lavfi -i "testsrc2=s=160x90:r=24:d=0.5" -f lavfi -i "sine=440:d=0.5"
    -c:v mpeg4 -c:a aac "${dir}/sdr_video.mp4"
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${FFMPEG_PROGRAM}" -v error
    -f lavfi -i "sine=640:d=0.5" -c:a pcm_s16le "${dir}/audio.wav"
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${FFMPEG_PROGRAM}" -v error
    -f lavfi -i "color=gold:s=90x92" -frames:v 1 -update 1 "${dir}/still.png"
    COMMAND_ERROR_IS_FATAL ANY)

execute_process(COMMAND "${EDITROOM_PROGRAM}" --format-check "${dir}/out"
    "${dir}/sdr_video.mp4" "${dir}/audio.wav" "${dir}/still.png"
    RESULT_VARIABLE result ERROR_VARIABLE diagnostics)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Format check exited ${result}\n${diagnostics}")
endif()
foreach(artifact sdr_video.mp4 audio.wav still.mp4 formats.room)
    if(NOT EXISTS "${dir}/out/${artifact}")
        message(FATAL_ERROR "Missing format check output ${artifact}\n${diagnostics}")
    endif()
endforeach()
if(NOT diagnostics MATCHES "reversed worst off by" OR
   NOT diagnostics MATCHES "mixed timeline" OR NOT diagnostics MATCHES "audio pcm_s16le")
    message(FATAL_ERROR "Format check did not report expected diagnostics\n${diagnostics}")
endif()

execute_process(COMMAND "${EDITROOM_PROGRAM}" --format-check "${dir}/out" "${dir}/missing.mp4"
    RESULT_VARIABLE result ERROR_VARIABLE diagnostics)
if(NOT result EQUAL 1 OR NOT diagnostics MATCHES "IMPORT FAILED")
    message(FATAL_ERROR "Format check must report missing input\n${diagnostics}")
endif()
file(REMOVE_RECURSE "${dir}")
