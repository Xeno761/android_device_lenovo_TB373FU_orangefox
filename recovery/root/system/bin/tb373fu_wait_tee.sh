#!/system/bin/sh
# Plaintext userdata is already verified and does not require TEE startup.
if [ "$(getprop vendor.recovery.crypto.profile)" = "plaintext" ]; then
    echo "Plaintext userdata detected; KeyMint verification skipped" > /tmp/tb373fu_tee.log
    stop keystore2
    setprop ctl.start recovery
    exit 0
fi
# A failed profile leaves crypto disabled but must not prevent UI/ADB startup.
if [ "$(getprop vendor.recovery.crypto.profile)" != "configured" ]; then
    setprop vendor.recovery.crypto.profile blocked
    echo "ROM crypto profile unavailable; leaving data encrypted" > /tmp/tb373fu_tee.log
    stop keystore2
    setprop ctl.start recovery
    exit 0
fi

# Some vendor stacks finish KeyMint configuration without advancing Soter
# from INIT_START to INIT_OK. Either signal lets the same verifier run.
# Keep the original wait budget for slower stacks. If neither property is
# usable, the bounded Binder and metadata probe still decides the outcome.
readiness=timeout
polls=0
while [ "$polls" -lt 150 ]; do
    teei=$(getprop vendor.soter.teei.init)
    km=$(getprop vendor.soter.teei.km.init)
    if [ "$(getprop init.svc.vendor.keymint-beanpod)" = "running" ]; then
        if [ "$teei" = "INIT_OK" ]; then
            readiness=soter
            break
        fi
        if [ "$teei" = "INIT_START" ] &&
           { [ "$km" = "config_patch_level_sucess" ] || [ "$km" = "config_patch_level_success" ]; }; then
            readiness=keymint
            break
        fi
    fi
    sleep 0.2
    polls=$((polls + 1))
done
sleep 0.2
if ! /system/bin/tb373fu_crypto_profile --verify > /tmp/tb373fu_crypto_verify.log 2>&1; then
    setprop vendor.recovery.crypto.profile blocked
fi
msg="tb373fu_wait_tee: readiness=$readiness polls=$polls profile=$(getprop vendor.recovery.crypto.profile) teei=$(getprop vendor.soter.teei.init) keymint=$(getprop init.svc.vendor.keymint-beanpod) gatekeeper=$(getprop init.svc.vendor.gatekeeper-beanpod)"
echo "$msg" > /dev/kmsg
{
    echo "$msg"
    getprop | grep -E "teei|soter|keymint|gatekeeper|keystore|init.svc|crypto|security_patch|version.release"
} > /tmp/tb373fu_tee.log 2>&1

# Start recovery UI once TEE / crypto profile verification has completed
setprop ctl.start recovery
exit 0
