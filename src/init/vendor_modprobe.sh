#! /vendor/bin/sh
#=============================================================================
# Copyright (c) 2019-2022 Qualcomm Technologies, Inc.
# All Rights Reserved.
# Confidential and Proprietary - Qualcomm Technologies, Inc.
#=============================================================================

VENDOR_DIR="/vendor/lib/modules"
VENDOR_DLKM_DIR="/vendor_dlkm/lib/modules"
MODPROBE="/vendor/bin/modprobe"

# Native Linux 6.12.120 supplier-first fast-path (works rootless on both BakaSU & Clean-DroidSpaces)
case "$(uname -r)" in
  6.12.*)
    load_vnd_batch() {
      ${MODPROBE} -a -q -b -d ${VENDOR_DLKM_DIR} "$@" 2>/dev/null || {
        for m in "$@"; do ${MODPROBE} -q -b -d ${VENDOR_DLKM_DIR} "$m" 2>/dev/null || true; done
      }
    }

    # Phase 1: Clocks, SPMI/PMIC, I2C/SPI, USB-PHY, DWC3 & WALT scheduler
    load_vnd_batch nvmem_qfprom qfprom-sys pm8941-pwrkey qcom-pon qcom-reboot-reason \
      pinctrl-spmi-gpio pinctrl-spmi-mpp qcom-vadc-common qcom-spmi-adc5-gen3 \
      qcom-i2c-pmic qcom-spmi-temp-alarm qcom-amoled-regulator qti_amoled_ecm \
      leds-qcom-lpg qti-ocp-notifier bcl_soc msm_gpi i2c-msm-geni spi-msm-geni \
      dispcc-sun gpucc-sun videocc-sun camcc-sun debugcc-sun repeater \
      repeater-qti-pmic-eusb2 redriver nb7vpq904m phy-msm-ssusb-qmp \
      phy-msm-snps-eusb2 phy-msm-m31-eusb2 wcd_usbss_i2c fsa4480_i2c \
      phy-generic eud dwc3-msm sched-walt

    # Phase 2: GLINK/QRTR/RPROC/UCSI/MiTEE + Modem/IPA/RMNET
    load_vnd_batch smp2p qcom_glink qcom_glink_smem qcom_smd qrtr-smd glink_pkt \
      glink_probe rproc_qcom_common qmi_helpers qcom_sysmon qcom_q6v5 \
      qcom_pil_info qcom_ramdump qcom_q6v5_pas qcom_pdr_msg pdr_interface \
      qti_pmic_glink ucsi_qti_glink altmode-glink qti-glink-adc qcom_spss \
      adsp_sleepmon frpc-adsprpc mitee_dlkm gh_rm_booster msm_memshare \
      msm_sharedmem qrtr-tun qsee_ipc_irq_bridge slimbus slim-qcom-ngd-ctrl \
      spss_utils gsim rmnet_mem ipam ipanetm rmnet_core rmnet_ctl rmnet_aps \
      rmnet_offload rmnet_perf rmnet_perf_tether rmnet_sch rmnet_shs rmnet_wlan

    # Phase 3: Display (msm_drm/mi_disp) + GPU (msm_kgsl) + Touch + FP + NFC
    load_vnd_batch hwid panel_event_notifier sync_fence msm_hw_fence \
      msm_ext_display hdcp_qseecom_dlkm msm_drm governor_msm_adreno_tz \
      governor_gpubw_mon bwmon memlat qcom_lpm qti_dmof_scmi llcc_heuristics \
      cdsprm qcom_cpuss_sleep_stats ddr_cdev qti_cpufreq_cdev qti_devfreq_cdev \
      qti_userspace_cdev msm_kgsl miev xiaomi_touch synaptics_tcm2 mi_fp \
      stm_nfc_i2c stm_st54se_gpio

    # Parallel Group A: MCA Charging -> Haptics + Flash + Camera + Video
    (
      load_vnd_batch mca_adsp_glink mca_basic_wireless mca_bmd mca_buckchg_jeita \
        mca_business_battery_comp mca_business_charger_comp mca_business_misc_comp \
        mca_charge_interface mca_charge_mievent mca_charger_thermal mca_common \
        mca_connector_antiburn mca_event mca_hwid mca_ibat_ocp_monitor mca_log \
        mca_lpd_detect mca_parse_dts mca_path_control mca_pd_auth mca_platform_base \
        mca_platform_bc12_class mca_platform_buckchg_class mca_platform_cp_class \
        mca_platform_fg_ic_ops mca_platform_loadsw_class mca_platform_wireless_class \
        mca_protocol_class mca_protocol_pd_class mca_protocol_qc_class mca_qcom_panel \
        mca_qcom_smem mca_qcom_subpmic_proxy mca_qcom_sysfs mca_quick_wireless \
        mca_smart_charge mca_soc_limit mca_strategy_buckchg mca_strategy_class \
        mca_strategy_fg_class mca_strategy_fg_comp mca_strategy_quickchg mca_sysfs \
        mca_vbat_ovp_monitor mca_wireless_revchg mca_workqueue bq27z561 sc8581 \
        nuvolta_1652 qcom_adsp_pd_protocol charger-ulog-glink qti_battery_debug
      load_vnd_batch qcom-hv-haptics swr_haptics_dlkm leds-qti-flash camera msm_video msm-eva
    ) &
    PID_A=$!

    # Parallel Group B: Full Audio Chain (LPASS + SoundWire + CS35L43 SmartPA + machine_dlkm)
    (
      load_vnd_batch pinctrl_lpi_dlkm q6_pdr_dlkm q6_notifier_dlkm gpr_dlkm \
        audio_pkt_dlkm audpkt_ion_dlkm q6_dlkm adsp_loader_dlkm audio_prm_dlkm \
        spf_core_dlkm snd_event_dlkm swr_dlkm swr_ctrl_dlkm swr_dmic_dlkm \
        swr_haptics_dlkm wcd_core_dlkm wcd9xxx_dlkm mbhc_dlkm wcd9378_slave_dlkm \
        wcd9378_dlkm wcd938x_slave_dlkm wcd938x_dlkm wcd939x_slave_dlkm wcd939x_dlkm \
        stub_dlkm hdmi_dlkm lpass_cdc_dlkm lpass_cdc_rx_macro_dlkm \
        lpass_cdc_tx_macro_dlkm lpass_cdc_wsa_macro_dlkm lpass_cdc_wsa2_macro_dlkm \
        lpass_cdc_va_macro_dlkm lpass_bt_swr_dlkm btfmcodec bt_fm_swr \
        wsa883x_dlkm wsa884x_dlkm cs35l43_dlkm machine_dlkm snd-usb-audio-qmi
    ) &
    PID_B=$!

    # Parallel Group C: BT UART + Wi-Fi 7 PCIe RC0/CNSS2 + qca_cld3_peach_v2 + Thermal/IR
    (
      load_vnd_batch msm_geni_serial wlan_firmware_service cnss_prealloc \
        cnss_utils cnss_nl cnss_plat_ipc_qmi_svc mhi qrtr-mhi pci-msm-drv \
        cnss2 btpower xiaomi_wifi_gpio gpio-mi-t1 minet mi_thermal_interface \
        qti_qmi_cdev qti_qmi_sensor_v2 hl7603 ir-spi qcom_stats qrng_dlkm \
        qce50_dlkm qca_cld3_peach_v2
    ) &
    PID_C=$!

    wait $PID_A $PID_B $PID_C

    # Boot ADSP AFTER Group A (haptics) + Group B (full audio/machine_dlkm) are loaded,
    # and BEFORE vendor.all.modules.ready=1 so BOTH QSH sensorspd (102 sensors) and
    # sun-asoc-snd (ALSA soundcard) initialize before sensors-hal & audio-hal start!
    if [ -w /sys/kernel/boot_adsp/boot ]; then
      echo 1 > /sys/kernel/boot_adsp/boot 2>/dev/null || true
    fi
    for _i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
      if grep -q running /sys/class/remoteproc/remoteproc0/state 2>/dev/null; then break; fi
      sleep 0.2
    done

    # Calibrate Xiaomi 15 (dada) LRA BEFORE vibratorfeature-hal-service & xmvibproxy start
    if [ -d /sys/class/qcom-haptics ]; then
      echo 8200 > /sys/class/qcom-haptics/fifo_vmax 2>/dev/null || true
      echo 1700 > /sys/class/qcom-haptics/mi_f0_ctrl 2>/dev/null || true
      for _n in fifo_vmax lra_frequency_hz lra_impedance mi_custom_vmax_ctrl mi_f0_ctrl mi_vmax_ctrl lra_calibration; do
        [ -e "/sys/class/qcom-haptics/$_n" ] && chown system:system "/sys/class/qcom-haptics/$_n" 2>/dev/null || true
      done
      chmod 0644 /sys/class/qcom-haptics/fifo_vmax 2>/dev/null || true
      chmod 0220 /sys/class/qcom-haptics/lra_calibration 2>/dev/null || true
    fi

    # Oplus 0-NEON ColorOS 17 bridges
    insmod /vendor/etc/hans/oplus_hans.ko 2>/dev/null || true
    insmod /odm/lib/modules/oplus_network_vnet.ko 2>/dev/null || true

    setprop vendor.all.modules.ready 1
    exit 0
    ;;
esac

# Stock 6.6 fallback (preserves 100% compatibility with 6.6.163-tarostream-r1 rollback)
POSSIBLE_DIRS="${VENDOR_DLKM_DIR} ${VENDOR_DIR}"
audio_arch=`getprop ro.boot.audio`

for dir in ${POSSIBLE_DIRS} ;
do
	if [ ! -e ${dir}/modules.load ]; then
		continue
	fi

	if [ "$audio_arch" == "audioreach" ]; then
		if [ -e ${dir}/modules.audio.ar.blocklist ]; then
			audio_blocklist_expr="$(sed -n -e 's/blocklist \(.*\)/\1/p' ${dir}/modules.audio.ar.blocklist | sed -e 's/-/_/g' -e 's/^/-e /')"
		fi
	else
		if [ -e ${dir}/modules.audio.legacy.blocklist ]; then
			audio_blocklist_expr="$(sed -n -e 's/blocklist \(.*\)/\1/p' ${dir}/modules.audio.legacy.blocklist | sed -e 's/-/_/g' -e 's/^/-e /')"
		fi
	fi

	if [ "X${audio_blocklist_expr}" = "X" ]; then
		audio_blocklist_expr="-e %"
	fi

	if [ -e ${dir}/modules.blocklist ]; then
		blocklist_expr="$(sed -n -e 's/blocklist \(.*\)/\1/p' ${dir}/modules.blocklist | sed -e 's/-/_/g' -e 's/^/-e /')"
	fi

	if [ "X${blocklist_expr}" = "X" ]; then
		blocklist_expr="-e %"
	fi

	load_modules=$(sed = ${dir}/modules.load | sed 'N;s/\n/\t/' | sort -uk2 | sort -nk1 | cut -f2- | grep -w -v ${blocklist_expr} | grep -w -v ${audio_blocklist_expr})
	first_module=$(echo ${load_modules} | cut -d " " -f1)
	other_modules=$(echo ${load_modules} | cut -d " " -f2-)
	if ! ${MODPROBE} -b -s -d ${dir} -a ${first_module} > /dev/null ; then
		continue
	fi
	for module in ${other_modules}; do
		( ${MODPROBE} -b -d ${dir} -a ${module} > /dev/null ) &
	done

	wait

	setprop vendor.all.modules.ready 1
	exit 0
done

exit 1
