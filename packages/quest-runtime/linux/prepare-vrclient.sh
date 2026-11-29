#!/bin/sh
set -eu

binary=${STEARLIGHT_STEAMVR_ROOT:-/opt/steamvr}/bin/linuxarm64/vrclient.so
current=$(sha256sum "$binary" | cut -d ' ' -f 1)
case "$current" in
    044680fbaafdcd5bd4c528ba908db6282ba5addaf542393637e2929c886940f8|522b94928f57668f7635736b2cf6c2c08186b78f66ad3d8f1e0f4b6f99503310) exit 0 ;;
    3708feebba34ff0d4ddda5c7cf1144c700608de52da13e3e73945db88f459bbf|8d5e78c472ac4b5a0e0021263275d90262ae1f5bb64dafb0ab37756cf78caf45)
        # The 0.5.11 Beta rebuild (20261125.6132624) has the same code and
        # patch sites, with a different build ID and timestamp.
        case "$current" in
            3708feebba34ff0d4ddda5c7cf1144c700608de52da13e3e73945db88f459bbf)
                expected=044680fbaafdcd5bd4c528ba908db6282ba5addaf542393637e2929c886940f8 ;;
            *) expected=522b94928f57668f7635736b2cf6c2c08186b78f66ad3d8f1e0f4b6f99503310 ;;
        esac
        temporary="$binary.quest-cleanup"
        trap 'rm -f "$temporary"' EXIT
        cp -p "$binary" "$temporary"
        # Frame OS 0.5.11 moves both cleanup loops and the RX padding.
        # Keep the same null-entry paths as 0.5.10.
        printf %s c8MWFA== | base64 -d | dd of="$temporary" bs=1 seek=2142004 conv=notrunc 2>/dev/null
        printf %s QgAAtY486RdADEC5izzpFw== | base64 -d | dd of="$temporary" bs=1 seek=8109312 conv=notrunc 2>/dev/null
        printf %s FsMWFA== | base64 -d | dd of="$temporary" bs=1 seek=2142392 conv=notrunc 2>/dev/null
        printf %s QgAAtQo96RdADEC56DzpFw== | base64 -d | dd of="$temporary" bs=1 seek=8109328 conv=notrunc 2>/dev/null
        printf %s IL17AAAAAAAgvXsAAAAAAA== | base64 -d | dd of="$temporary" bs=1 seek=96 conv=notrunc 2>/dev/null
        # Use the normal filter for dashboard events 502/503 on Quest.
        # The new F1 25 special case enters the application state while the
        # event state is locked, tripping Valve's lock-order assertion.
        printf %s 3///Fw== | base64 -d | dd of="$temporary" bs=1 seek=1183484 conv=notrunc 2>/dev/null
        [ "$(sha256sum "$temporary" | cut -d ' ' -f 1)" = "$expected" ] || exit 1
        mv "$temporary" "$binary"
        echo 'STEARLIGHT QUEST BROWSER TEXTURE CLEANUP GUARD READY'
        exit 0 ;;
    e25ae6c21d398a8f047439c98a756013f289f48f65199eaaf3b1f17b510e09e6) exit 0 ;;
    17a39eb970487dcd26ca90ca06de54d8acf02213ed1ddf967e2cc37dc8bb5158)
        temporary="$binary.quest-cleanup"
        trap 'rm -f "$temporary"' EXIT
        cp -p "$binary" "$temporary"
        # Frame OS 0.5.10 retains both null dereferences. Skip to the
        # existing iterator increment only when the shared entry is null.
        printf %s f8gWFA== | base64 -d | dd of="$temporary" bs=1 seek=2136900 conv=notrunc 2>/dev/null
        printf %s QgAAtaI36RdADEC5fzfpFw== | base64 -d | dd of="$temporary" bs=1 seek=8109376 conv=notrunc 2>/dev/null
        printf %s IsgWFA== | base64 -d | dd of="$temporary" bs=1 seek=2137288 conv=notrunc 2>/dev/null
        printf %s QgAAtf436RdADEC53DfpFw== | base64 -d | dd of="$temporary" bs=1 seek=8109392 conv=notrunc 2>/dev/null
        printf %s YL17AAAAAABgvXsAAAAAAA== | base64 -d | dd of="$temporary" bs=1 seek=96 conv=notrunc 2>/dev/null
        [ "$(sha256sum "$temporary" | cut -d ' ' -f 1)" = e25ae6c21d398a8f047439c98a756013f289f48f65199eaaf3b1f17b510e09e6 ] || exit 1
        mv "$temporary" "$binary"
        echo 'STEARLIGHT QUEST BROWSER TEXTURE CLEANUP GUARD READY'
        exit 0 ;;
    4861da7be5595d15631d608d7db993b67601a0a85556d653e514a2e25fc06381) exit 0 ;;
    7d349879aca7d51d0c100d9e00d9a324cf840ce0228f21f5379545d660da353e)
        temporary="$binary.quest-cleanup"
        trap 'rm -f "$temporary"' EXIT
        cp -p "$binary" "$temporary"
        # SteamOS 0.5.7 moves both cleanup loops and adds members to their
        # owner. Preserve the two null-entry checks at the new verified sites.
        # The stubs occupy zero padding after the RX segment, before RW data.
        printf %s gcQWFA== | base64 -d | dd of="$temporary" bs=1 seek=2139044 conv=notrunc 2>/dev/null
        printf %s QgAAtaA76RdADEC5fTvpFw== | base64 -d | dd of="$temporary" bs=1 seek=8107432 conv=notrunc 2>/dev/null
        printf %s JMQWFA== | base64 -d | dd of="$temporary" bs=1 seek=2139432 conv=notrunc 2>/dev/null
        printf %s QgAAtfw76RdADEC52jvpFw== | base64 -d | dd of="$temporary" bs=1 seek=8107448 conv=notrunc 2>/dev/null
        printf %s yLV7AAAAAADItXsAAAAAAA== | base64 -d | dd of="$temporary" bs=1 seek=96 conv=notrunc 2>/dev/null
        [ "$(sha256sum "$temporary" | cut -d ' ' -f 1)" = 4861da7be5595d15631d608d7db993b67601a0a85556d653e514a2e25fc06381 ] || exit 1
        mv "$temporary" "$binary"
        echo 'STEARLIGHT QUEST BROWSER TEXTURE CLEANUP GUARD READY'
        exit 0 ;;
    6742092521ddcfd14cf32d72dbdc8a1ee8732bd1dbdaa9af84b810b92ab750a7) exit 0 ;;
    19b2b9a2b512eb2cb25f0de9c60c20c6b82c78f29384e2fcec4487c507a4e8b0)
        temporary="$binary.quest-cleanup"
        trap 'rm -f "$temporary"' EXIT
        cp -p "$binary" "$temporary"
        # Frame OS 0.4.5 has two copies of this cleanup loop. Both must
        # skip empty shared-resource entries before reading their fields.
        printf %s x6IRFA== | base64 -d | dd of="$temporary" bs=1 seek=1695360 conv=notrunc 2>/dev/null
        printf %s QgAAtVld7hdADEC5N13uFw== | base64 -d | dd of="$temporary" bs=1 seek=6318492 conv=notrunc 2>/dev/null
        printf %s a6IRFA== | base64 -d | dd of="$temporary" bs=1 seek=1695744 conv=notrunc 2>/dev/null
        printf %s QgAAtbVd7hdADEC5k13uFw== | base64 -d | dd of="$temporary" bs=1 seek=6318508 conv=notrunc 2>/dev/null
        printf %s vGlgAAAAAAC8aWAAAAAAAA== | base64 -d | dd of="$temporary" bs=1 seek=96 conv=notrunc 2>/dev/null
        [ "$(sha256sum "$temporary" | cut -d ' ' -f 1)" = 6742092521ddcfd14cf32d72dbdc8a1ee8732bd1dbdaa9af84b810b92ab750a7 ] || exit 1
        mv "$temporary" "$binary"
        echo 'STEARLIGHT QUEST BROWSER TEXTURE CLEANUP GUARD READY'
        exit 0 ;;
    4eed284d0aa7322d56fc0cd8ed0530d8b6e7310934490b74d0529ba7043945b3) exit 0 ;;
    fe967dcc0d97dab984bd9acc1dc522fcecbcf9beb794fdd7ec156334ec31e313) ;;
    *) echo 'Quest texture cleanup guard does not match this SteamVR build; leaving it unchanged.' >&2; exit 1 ;;
esac

# This build dereferences empty entries while releasing shared GL/Vulkan
# resources after browser texture replacement. Branch to a null check before
# reading the GL semaphore field. Non-null entries execute the original load
# and resume the original cleanup; null entries advance the existing iterator.
# The four-instruction stub uses verified zero padding after the RX segment.
# Extend its file/memory bounds by 18 bytes, within the existing alignment gap.
# File size, data segments, stack, registers and synchronization stay intact.
temporary="$binary.quest-cleanup"
trap 'rm -f "$temporary"' EXIT
cp -p "$binary" "$temporary"
printf %s rIYRFA== | base64 -d |
    dd of="$temporary" bs=1 seek=1680040 conv=notrunc 2>/dev/null
printf %s QgAAtXR57hdADEC5UnnuFw== | base64 -d |
    dd of="$temporary" bs=1 seek=6274392 conv=notrunc 2>/dev/null
printf %s aL1fAAAAAABovV8AAAAAAA== | base64 -d |
    dd of="$temporary" bs=1 seek=96 conv=notrunc 2>/dev/null
if [ "$(sha256sum "$temporary" | cut -d ' ' -f 1)" != \
     4eed284d0aa7322d56fc0cd8ed0530d8b6e7310934490b74d0529ba7043945b3 ]; then
    echo 'Quest texture cleanup guard failed validation.' >&2
    exit 1
fi
mv "$temporary" "$binary"
echo 'STEARLIGHT QUEST BROWSER TEXTURE CLEANUP GUARD READY'
