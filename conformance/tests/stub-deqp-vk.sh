#!/bin/sh
# Stands in for deqp-vk in tests/deqp.rs: runs the cases of its case list by
# the last part of their names and prints what deqp-vk prints. Files in
# $STUB_STATE carry what one process does to the others.
#
#   *.pass     passes, and so does the runner's canary unless
#              $STUB_CANARY_FAILS is set
#   *.fail     fails
#   *.later    fails once $STUB_STATE/later.fails exists, and passes before
#   *.lose     loses the device: the first time, holds $STUB_STATE/lost for
#              three seconds, which the processes running at the time see,
#              and then ends the run
#   *.victim   waits up to 5 s for $STUB_STATE/lost; loses the device when
#              it appears, and marks that in $STUB_STATE/victim.lost, and
#              passes otherwise. It does not wait once that first hold is
#              over
#   *.hurt     the same, but fails, and marks $STUB_STATE/hurt.failed
#   *.flip     loses the device the second time it runs, and passes every
#              other time
#   *.crowd    loses the device the first time it runs, and passes every
#              other time: a crash no other case explains
#   *.icb      passes with MESA_KK_DEBUG=force_icb, fails otherwise
#   *.dlo      passes with the driconf variable
#              kk_expose_device_local_only_memory_type=true, fails otherwise
#   *.hang     prints nothing more for 30 seconds
#   *.silent   ends the process at once, with nothing printed
#   *.vuid     passes and prints a message of the validation layers
#
# The probe's first case prints the loader's driver messages for
# $VK_DRIVER_FILES, or $STUB_ICD_DIR when set, and $STUB_DRIVER, and writes a
# test log with a driverVersion; its second adds a memoryTypeCount, 2 with
# kk_expose_device_local_only_memory_type=true and 1 otherwise.
#
# $STUB_EXIT makes every process but the probe's end badly after its last
# case, as in the teardown of its device: `crash` dies by SIGSEGV, `once`
# does so in the first such process only, `hang` prints nothing more for 30
# seconds.
#
# With $VK_LOADER_DEBUG naming `layer`, the process first logs an instance
# as the loader does, with the layer of $VK_INSTANCE_LAYERS inserted unless
# $STUB_NO_LAYER is set, or $VK_LOADER_LAYERS_DISABLE is ~all~ and
# $VK_LOADER_LAYERS_ALLOW does not name the layer, as the loader decides.
caselist=
qpa=
for arg in "$@"; do
    case "$arg" in
        --deqp-caselist-file=*) caselist=${arg#*=} ;;
        --deqp-log-filename=*) qpa=${arg#*=} ;;
    esac
done

# lose_device: print what deqp-vk prints for a lost device and end the run.
lose_device() {
    echo "  DeviceLost (VK_ERROR_DEVICE_LOST)"
    echo "Test run was ABORTED!"
    exit 1
}

# wait_lost: succeed once $STUB_STATE/lost exists, within 5 s; fail at once
# when the device was already lost and the hold is over.
wait_lost() {
    tries=0
    while [ "$tries" -lt 50 ] && [ ! -e "$STUB_STATE/lost.over" ]; do
        [ -e "$STUB_STATE/lost" ] && return 0
        sleep 0.1
        tries=$((tries + 1))
    done
    return 1
}

# count <name>: print how many times this case of <name> has run, this one
# included.
count() {
    n=$(($(cat "$STUB_STATE/$1.count" 2>/dev/null || echo 0) + 1))
    echo "$n" > "$STUB_STATE/$1.count"
    echo "$n"
}

case "$VK_LOADER_DEBUG" in
    *layer*)
        disabled=
        if [ "$VK_LOADER_LAYERS_DISABLE" = "~all~" ] &&
           [ "$VK_LOADER_LAYERS_ALLOW" != "$VK_INSTANCE_LAYERS" ]; then
            disabled=1
        fi
        if [ -n "$VK_INSTANCE_LAYERS" ] && [ -z "$STUB_NO_LAYER" ] && [ -z "$disabled" ]; then
            echo "[Vulkan Loader] INFO | LAYER:   Insert instance layer \"$VK_INSTANCE_LAYERS\" ($VK_LAYER_PATH/../../../lib/libVkLayer_khronos_validation.dylib)"
        fi
        echo "[Vulkan Loader] LAYER:          vkCreateInstance layer callstack setup to:"
        ;;
esac

while read -r case; do
    [ -n "$case" ] || continue
    case "$case" in
        *.silent) exit 1 ;;
    esac
    printf "\nTest case '%s'..\n" "$case"
    case "$case" in
        dEQP-VK.info.device_properties)
            probe=1
            echo "[Vulkan Loader] DRIVER:         Found ICD manifest file ${STUB_ICD_DIR:-$VK_DRIVER_FILES}/stub_icd.json, version 1.0.1"
            echo "[Vulkan Loader] DRIVER:                Using \"Stub GPU\" with driver: \"$STUB_DRIVER\""
            printf '\tdriverVersion = 109457507\n' > "$qpa"
            echo "  Pass (Pass)"
            ;;
        dEQP-VK.info.device_memory_properties)
            types=1
            [ "$kk_expose_device_local_only_memory_type" = true ] && types=2
            printf '\tmemoryTypeCount = %s\n' "$types" >> "$qpa"
            echo "  Pass (Pass)"
            ;;
        dEQP-VK.api.smoke.triangle)
            if [ -n "$STUB_CANARY_FAILS" ]; then
                echo "  Fail (no triangle)"
            else
                echo "  Pass (Rendering succeeded)"
            fi
            ;;
        *.pass)
            echo "  Pass (Pass)"
            ;;
        *.fail)
            echo "  Fail (bad result)"
            ;;
        *.later)
            if [ -e "$STUB_STATE/later.fails" ]; then
                echo "  Fail (bad result)"
            else
                echo "  Pass (Pass)"
            fi
            ;;
        *.lose)
            if [ ! -e "$STUB_STATE/lost.over" ]; then
                touch "$STUB_STATE/lost"
                sleep 3
                touch "$STUB_STATE/lost.over"
                rm -f "$STUB_STATE/lost"
            fi
            lose_device
            ;;
        *.victim)
            if wait_lost; then
                touch "$STUB_STATE/victim.lost"
                lose_device
            fi
            echo "  Pass (Pass)"
            ;;
        *.hurt)
            if wait_lost; then
                touch "$STUB_STATE/hurt.failed"
                echo "  Fail (wrong result)"
            else
                echo "  Pass (Pass)"
            fi
            ;;
        *.flip)
            [ "$(count flip)" -eq 2 ] && lose_device
            echo "  Pass (Pass)"
            ;;
        *.crowd)
            [ "$(count crowd)" -eq 1 ] && lose_device
            echo "  Pass (Pass)"
            ;;
        *.icb)
            if [ "$MESA_KK_DEBUG" = force_icb ]; then
                echo "  Pass (Pass)"
            else
                echo "  Fail (no MESA_KK_DEBUG=force_icb)"
            fi
            ;;
        *.dlo)
            if [ "$kk_expose_device_local_only_memory_type" = true ]; then
                echo "  Pass (Pass)"
            else
                echo "  Fail (no DEVICE_LOCAL-only type)"
            fi
            ;;
        *.hang)
            sleep 30
            ;;
        *.vuid)
            echo "Validation Error: [ VUID-vkCmdDraw-None-08600 ] | MessageID = 0x941b7a8b"
            echo "vkCmdDraw(): the stub's pipeline layout does not match."
            echo "Objects: 1"
            echo "    [0] VkCommandBuffer 0x1"
            echo
            echo "  Pass (Pass)"
            ;;
    esac
done < "$caselist"
echo "DONE!"
if [ -z "$probe" ]; then
    case "$STUB_EXIT" in
        crash) kill -SEGV $$ ;;
        once) [ "$(count exit)" -eq 1 ] && kill -SEGV $$ ;;
        hang) sleep 30 ;;
    esac
fi
