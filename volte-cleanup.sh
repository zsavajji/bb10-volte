#!/bin/sh
# Takes the phone back to stock, or clears what can get in the way of a clean VoLTE install. Run as root:
#   cat volte-cleanup.sh | sh             shows what it would do and changes nothing
#   cat volte-cleanup.sh | sh -s apply    does it, keeping a copy of what it removes
#   (not "sh volte-cleanup.sh": the shell refuses script files on untrusted paths)
# After apply: reboot. To install again: then install volte.zip with /var/rootdata/installer, reboot again.
# After the reboot ims_rrm still runs: stock starts it on every phone, and with the stock settings
# it stays idle and calls use 3G or 2G.
#
# Removes: running ims_manager daemons, /var/addons/volte, any other addon carrying this addon's
# files, /var/rootdata/volte, the cdsc_xml override, /var/ims/carrier/imsconfig_*.xml newer than
# the OS build, and old runtime logs. It never removes stock files. It writes the stock content back
# into the /var/dca/sources files the daemon changes (IMS and radio settings).
# Also removes the third-party bb10-volte-vn addon and everything it leaves, because its boot script
# deletes /var/addons/volte. If its service is installed, its own uninstall runs first, since only
# that service's journal holds the IMS settings and voice policy it replaced.
# The installer copies over an existing folder and never deletes, and a leftover
# carrier-<id>-volte.xml would beat the profile the daemon builds, so the folder has to go.
# ims_rrm reads and saves imsconfig_<carrier id>.xml, and imsconfig_user.xml can override the SIM's
# identities. It may write them again later, starting from the current settings.
#
# Leaves alone: other addons, the rest of /var/dca/sources, and any bb10-volte-vn zip in the shared
# folders, which is only listed: reinstalling it would remove this addon again. Not undone: the
# modem's own copy of the voice settings (see "IMS settings" below).

# Some root shells can't run grep from their own PATH, and a failed grep would read as "nothing found".
PATH=/proc/boot:/bin:/usr/bin:/sbin:/usr/sbin:$PATH

MODE=${1:-check}
case $MODE in
    check|apply) ;;
    *) echo "Unknown option: $MODE. Use apply, or nothing to only look."; exit 1 ;;
esac

# /var/addons is missing until the first addon is installed.
ROOT_CHECK=/var/addons
[ -e "$ROOT_CHECK" ] || ROOT_CHECK=/var/
if [ ! -w "$ROOT_CHECK" ]; then
    echo "Cannot write to $ROOT_CHECK: run this as root."
    exit 1
fi

PPS_DATA=/pps/services/cds/cnice/status_persistent
PATHTRUST=/proc/boot/pathtrust
PY=/usr/bin/python3.2
VN_BASE=/var/rootdata/q10_volte
VN_PENDING=/var/rootdata/bb10-volte-cleanup-pending
# The brackets stop grep from matching its own line in pidin.
VN_SCRIPTS='[b]b10-volte[.]sh|[a]ddon-start[.]sh'
VN_SERVICE='[q]10_volte'
BACKUP=/accounts/1000/shared/documents/volte-cleanup-backup-$(date +%Y%m%d-%H%M%S)
FAILED=0

# Checked before anything changes, so a failed backup leaves the phone as it was.
if [ "$MODE" = apply ] && ! mkdir -p "$BACKUP"; then
    echo "Cannot create $BACKUP. Nothing was changed."
    exit 1
fi

daemon_pids() {
    pidin arg 2>/dev/null | grep '[i]ms_manager' | while read -r pid prog rest; do
        case $prog in ims_manager|*/ims_manager) echo "$pid" ;; esac
    done
}

# kill returns before the daemon has exited, and it may take 15 s to stop ims_rrm.
wait_for_daemons() {
    waited=0
    while [ -n "$(daemon_pids)" ]; do
        [ "$waited" -ge "$1" ] && return 1
        sleep 1
        waited=$((waited + 1))
    done
    return 0
}

remove() {
    echo "$1:"
    ls -lR "$1"
    if [ "$MODE" != apply ]; then
        echo "  would remove it"
        return
    fi

    copy=$BACKUP$1
    if ! mkdir -p "${copy%/*}" || ! cp -R "$1" "$copy"; then
        echo "  could not back it up, so it was left in place"
        FAILED=1
        return
    fi

    if rm -rf "$1"; then
        echo "  removed, copy in $copy"
    else
        echo "  could not remove it"
        FAILED=1
    fi
}

pids_matching() {
    pidin arg 2>/dev/null | grep -E "$1" | while read -r pid rest; do echo "$pid"; done
}

stop_matching() {
    [ -n "$(pids_matching "$1")" ] || return 0
    kill $(pids_matching "$1") 2>/dev/null
    waited=0
    while [ -n "$(pids_matching "$1")" ] && [ "$waited" -lt 10 ]; do
        sleep 1
        waited=$((waited + 1))
    done
    [ -z "$(pids_matching "$1")" ] || kill -9 $(pids_matching "$1") 2>/dev/null
}

# Same environment as its bb10-volte.sh. Its files lose their trust at every reboot.
vn_uninstall() {
    for file in "$VN_BASE"/device/*; do
        "$PATHTRUST" "!$file"
    done
    (
        cd / &&
            LD_LIBRARY_PATH=/base/usr/lib:/base/lib:/base/lib/dll:/radio/lib:/radio/lib/dll:/radio/usr/lib:/proc/boot \
            PYTHONHOME=/usr PYTHONPATH=/usr/lib/python32.zip:/usr/lib/python3.2/lib-dynload \
            "$PY" "$VN_BASE/device/install.py" uninstall
    )
}

is_vn_addon() {
    [ -e "$1/data/bb10-volte.sh" ] || [ -e "$1/data/volte-enabler-cleaner.sh" ] ||
        [ "${1##*/}" = q10-unicom-volte ] || [ "${1##*/}" = bb10-volte-vn ]
}

# Only this addon's own files count as a conflict, since other addons are none of our business.
is_this_addon() {
    [ -e "$1/init/ims_manager" ] ||
        [ -e "$1/init/devnp-volte-swcrypto.so" ] ||
        grep -q '^Package-Id:[ ]*volte[^a-zA-Z0-9_-]*$' "$1/MANIFEST" 2>/dev/null
}

echo "--- running daemons"
pids=$(daemon_pids)
if [ -z "$pids" ]; then
    echo "none"
elif [ "$MODE" != apply ]; then
    echo "would stop:" $pids
else
    kill $pids
    if ! wait_for_daemons 20; then
        kill -9 $(daemon_pids) 2>/dev/null
        if ! wait_for_daemons 5; then
            echo "Could not stop:" $(daemon_pids) ". Nothing was removed. Reboot and try again."
            exit 1
        fi
    fi
    echo "stopped:" $pids
fi

# 3.1.3-6 to 3.1.3-9 linked a patched radio process over the system one. Drop the link before the file it points to.
for dir in /var/addons/*; do
    [ -f "$dir/init/qct_rrm_sms_debug" ] || continue
    [ "$(cksum < /radio/bin/qct_rrm)" = "$(cksum < "$dir/init/qct_rrm_sms_debug")" ] || continue
    if [ "$MODE" != apply ]; then
        echo "$dir: would remove its link over the radio process"
    elif ! rm -f /radio/bin/qct_rrm; then
        echo "$dir: could not remove its link over the radio process. Addon files were kept."
        exit 1
    fi
done

echo "--- bb10-volte-vn"
if [ "$MODE" != apply ]; then
    found=$(pids_matching "$VN_SCRIPTS|$VN_SERVICE")
    [ -n "$found" ] && echo "would stop:" $found
    [ -f "$VN_BASE/installation.json" ] && echo "would run its uninstall, which restores the IMS settings it changed"
    [ -n "$found" ] || [ -f "$VN_BASE/installation.json" ] || echo "none"
else
    stop_matching "$VN_SCRIPTS"
    # If its uninstall fails below, this keeps it from removing this addon again at the next boot.
    for dir in /var/addons/*; do
        is_vn_addon "$dir" && [ -d "$dir/data" ] && touch "$dir/data/no-auto-install"
    done
    rm -f "$VN_PENDING"
    if [ -f "$VN_BASE/installation.json" ]; then
        if vn_uninstall; then
            echo "its uninstall finished"
        else
            echo "Its uninstall failed: see above. It was told not to reinstall itself, and its files were"
            echo "kept, because its journal is the only record of the original IMS settings."
            echo "IMS may still be running: wait 6 minutes after boot and try again. If this repeats, send this output."
            exit 1
        fi
    fi
    stop_matching "$VN_SERVICE"
fi

echo "--- cdsc_xml override"
xml=$(grep '^cdsc_xml::' "$PPS_DATA" 2>/dev/null | tail -n 1)
xml=${xml#cdsc_xml::}
if [ -z "$xml" ]; then
    echo "none"
elif [ "$MODE" != apply ]; then
    echo "would clear: $xml"
else
    [ -f "$xml" ] && cp "$xml" "$BACKUP/"
    echo "cdsc_xml::" >> "$PPS_DATA"
    now=$(grep '^cdsc_xml::' "$PPS_DATA" | tail -n 1)
    if [ "$now" = "cdsc_xml::" ]; then
        echo "cleared: $xml"
    else
        echo "could not clear: $xml"
        FAILED=1
    fi
fi

# The daemon writes these DCA sources with no backup. Their stock content is the same on every
# phone, since there is one rooted OS build (read on a clean Q10): headers only, and omadm's file
# empty, as stock omadm clears it at every boot. The modem keeps its NV copy of the radio_common
# keys, since the radio service only writes a key that is present.
echo "--- IMS settings"
DCA=/var/dca/sources
CPC=services/carrier_config/radio_common/cellular_protocol_configuration
DCA_CHANGED=0
restore_stock() {
    # A file stock does not have is not ours to create.
    [ -f "$1" ] || return
    [ "$(cat "$1")" = "$2" ] && return
    if [ "$MODE" != apply ]; then
        echo "would restore to stock: $1"
        return
    fi
    if [ -f "$1" ] && { ! mkdir -p "$BACKUP${1%/*}" || ! cp "$1" "$BACKUP$1"; }; then
        echo "could not back up $1, so it was left as it is"
        FAILED=1
        return
    fi
    # Writing into the file keeps its stock owner and mode. Only shell builtins here: the phone
    # lacks some commands, and a missing one still truncates the file its redirection opened.
    if [ -n "$2" ]; then echo "$2" > "$1"; else : > "$1"; fi && DCA_CHANGED=1 &&
        echo "restored to stock: $1" || { echo "could not restore $1"; FAILED=1; }
}
restore_stock $DCA/ims/services/carrier_config/ims/ims @ims
restore_stock $DCA/ims/services/carrier_config/ims/ir92 @ir92
# Only the Wi-Fi calling switch creates this one; header only is what /pps holds on a stock phone.
restore_stock $DCA/ims/services/carrier_config/epdg/epdg @epdg
restore_stock $DCA/ims/services/carrier_config/ims/wfc @wfc
restore_stock $DCA/test/services/carrier_config/radio_qct/ims @ims
for src in ims ims_defaults test; do
    restore_stock $DCA/$src/$CPC @cellular_protocol_configuration
done
restore_stock $DCA/omadm/$CPC ""
# dca copies the sources into /pps, where ims_rrm and the radio read them.
if [ "$DCA_CHANGED" = 1 ]; then
    if dca -s -a /pps >/dev/null 2>&1 && ! grep -q '^IMS_always_on' /pps/services/carrier_config/ims/ims; then
        echo "loaded into /pps"
    else
        echo "/pps still has the VoLTE settings: they go after a reboot"
    fi
fi
# Stock has no escreens/config object at all.
if grep -q '^voice_domain_preference_EUTRAN_override' /pps/services/escreens/config 2>/dev/null; then
    if [ "$MODE" != apply ]; then
        echo "would clear voice_domain_preference_EUTRAN_override"
    elif echo "-voice_domain_preference_EUTRAN_override" >> /pps/services/escreens/config; then
        echo "cleared voice_domain_preference_EUTRAN_override"
    else
        echo "could not clear voice_domain_preference_EUTRAN_override"
        FAILED=1
    fi
fi

echo "--- VPN service"
# Wi-Fi calling: vpn_pps saves the rove manager's ePDG profile in its config, and the stock vpn_pps,
# which has no epdg adapter, exits at start while the profile is there: no VPNs and no IMS IPsec.
# A vpn_pps running with epdg would save the profile again as it exits, so it is stopped first, and
# the stock one is started as the phone runs it (uid 49, gid 0, its groups).
VPN_CONF=/var/etc/netsecure/vpn_pps.conf
VPN_ID=49:0,49,25,385,1000,1200,1002,1202,1006,1206,1007,1207,1008,1208
vpn_epdg_running() { pidin -p vpn_pps arg 2>/dev/null | grep -q '[v]pn_pps.* epdg'; }
if grep -q '"owner":"RoveMgr"' "$VPN_CONF" 2>/dev/null || vpn_epdg_running; then
    if [ "$MODE" != apply ]; then
        echo "would remove the Wi-Fi calling profile from $VPN_CONF and run vpn_pps without epdg"
    else
        mkdir -p "$BACKUP${VPN_CONF%/*}" && cp "$VPN_CONF" "$BACKUP$VPN_CONF" 2>/dev/null
        if vpn_epdg_running; then
            slay -s TERM vpn_pps >/dev/null 2>&1
            n=0
            while [ -e /pps/services/vpn/status ] && [ $n -lt 10 ]; do sleep 1; n=$((n + 1)); done
        fi
        # grep -v fails when no line is left, which is fine. Writing into the file keeps its owner.
        grep -v '"owner":"RoveMgr"' "$VPN_CONF" > "$VPN_CONF.tmp" 2>/dev/null
        if cat "$VPN_CONF.tmp" > "$VPN_CONF"; then
            echo "removed the Wi-Fi calling profile from $VPN_CONF"
        else
            echo "could not rewrite $VPN_CONF"
            FAILED=1
        fi
        rm -f "$VPN_CONF.tmp"
        if ! pidin -p vpn_pps arg 2>/dev/null | grep -q '[v]pn_pps'; then
            on -d -u $VPN_ID -A nonroot,allow /base/usr/sbin/vpn_pps -p </dev/null >/dev/null 2>&1
            sleep 3
            if pidin -p vpn_pps arg 2>/dev/null | grep -q '[v]pn_pps'; then
                echo "started vpn_pps"
            else
                echo "vpn_pps is not running: it starts again after a reboot"
            fi
        fi
    fi
fi

echo "--- addons"
for dir in /var/addons/*; do
    [ -d "$dir" ] || continue
    if [ "$dir" = /var/addons/volte ] || is_this_addon "$dir" || is_vn_addon "$dir"; then
        grep '^Package-Version' "$dir/MANIFEST" 2>/dev/null
        remove "$dir"
    elif grep -qE 'ims_rrm|cdsc_xml|carrier_config/ims' "$dir/init/start.sh" "$dir/MANIFEST" 2>/dev/null; then
        echo "$dir: kept, but it mentions IMS. Check it by hand if the problem remains."
    else
        echo "$dir: kept"
    fi
done

echo "--- leftovers"
for path in /var/rootdata/volte /var/tmp/bb10-volte /var/log/bb10-volte-snaps /var/run/bb10_volte_stats.txt \
    "$VN_BASE" "$VN_BASE"_stage_* "$VN_PENDING" /var/rootdata/volte-enabler-backup-* \
    /var/rootdata/bb10-volte-addon.log /var/rootdata/.bb10-volte-root-test /var/rootdata/.cleaner-root-test \
    /var/rootdata/.volte-enabler-cleaner-voice.py /pps/volte_probe \
    /accounts/1000/shared/downloads/bb10-volte-boot-trace.txt /accounts/1000/shared/downloads/bb10-volte-diag-*.txt; do
    [ -e "$path" ] && remove "$path"
done

# Stock files keep the OS build date, and the daemon never rewrites this one. If the date can't be
# compared, the file stays.
STOCK_REF=/var/dca/sources/ims/services/carrier_config/ims/emergency
for path in /var/ims/carrier/imsconfig_*.xml; do
    [ -e "$path" ] || continue
    if [ -e "$STOCK_REF" ] && [ "$path" -nt "$STOCK_REF" ]; then
        remove "$path"
    else
        echo "$path: kept, it may be stock"
    fi
done

echo "--- installer"
if [ -x /var/rootdata/installer ]; then
    echo "/var/rootdata/installer is present"
else
    echo "/var/rootdata/installer is MISSING: volte.zip cannot be installed without it"
fi

# Another patch can leave files here too, but stock files live alongside them with no copy to
# restore, so only list them. Stock DCA files are dated when the OS was built.
echo "--- for review, not changed"
ls -l /var/rootdata /var/ims /var/radio/cdsc 2>&1
ls -l /accounts/1000/shared/*/bb10-volte-vn* /accounts/1000/shared/*/volte-enabler-cleaner.sh \
    /accounts/1000/shared/*/volte-diag.sh 2>/dev/null
find /var/dca/sources -type f 2>/dev/null | while read -r file; do
    ls -l "$file"
done

echo
if [ "$MODE" != apply ]; then
    echo "Nothing was changed. To do this: cat volte-cleanup.sh | sh -s apply"
    exit 0
fi

# Files are owned by root; this lets the normal user read and delete them.
chmod -R g+rwX "$BACKUP"

if [ "$FAILED" != 0 ]; then
    echo "Some steps failed: see above. Copies are in $BACKUP"
    exit 1
fi

echo "Done. Copies are in $BACKUP"
echo "They can hold APN logins and SIM identities: do not send them to anyone as they are."
echo "Next: reboot. That ends the patched ims_rrm; the one stock starts after it is normal."
echo "To install VoLTE again after that reboot: run /var/rootdata/installer /path/to/volte.zip, keep its output, reboot again."
