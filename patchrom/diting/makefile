# MIUI V5 (patchrom kitkat) for the AOSP 4.4.4 diting port.
# Lives at /srv/patchrom/diting on kkbuild; see tools/mkmiui.sh.
#
# stockrom.zip is our own deodexed KitKat /system (tools/mkmiui.sh makes it).

local-zip-file     := stockrom.zip
local-out-zip-file := MIUI_diting.zip
local-density      := XXHDPI

# AOSP apps kept: nothing in MIUI replaces them (KkUpdater: ours, answers
# Settings' "system update" in place of MIUI's Updater)
local-phone-apps := Bluetooth CertInstaller DocumentsUI HTMLViewer KeyChain \
                    LatinIME PinyinIME PacProcessor PrintSpooler \
                    UserDictionaryProvider Camera2 BasicDreams \
                    KkUpdater
local-phone-priv-apps := BackupRestoreConfirmation DefaultContainerService \
                    ExternalStorageProvider InputDevices ProxyHandler \
                    SharedStorageBackup Shell MusicFX WallpaperCropper

# MIUI apps left out: services for the Chinese market that need accounts,
# payment or a carrier, and the OTA updater
local-miui-removed-apps := GameCenter GameCenterSDKService O2O SuperMarket \
                    PaymentService Updater MiLinkService VoiceAssist \
                    BaiduNetworkLocation

local-modified-apps :=
local-modified-jars :=
local-miui-modified-apps :=

local-pre-zip := local-pre-zip-misc

include $(PORT_BUILD)/porting.mk

# device fixups on out/ZIP before it is packed
local-pre-zip-misc:
	@echo ">>> diting fixups"
	$(hide) ./customize_zip.sh $(ZIP_DIR)
