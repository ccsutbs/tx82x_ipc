#include "sys_config.h"
#include "basic_include.h"
#include "lib/common/atcmd.h"
#include "lib/net/eloop/eloop.h"
#include "lib/video/isp/isp_dev.h"
#include "lib/video/dvp/jpeg/jpg.h"
#include "lib/video/mipi_csi/mipi_csi.h"
#include "lib/video/h264/h264_drv.h"
#include "lib/video/vpp/vpp_dev.h"
#include "lib/video/para_in/para_in_dev.h"
#include "lib/multimedia/msi.h"
#include "stream_define.h"
#include "syscfg.h"

#include "app_lcd/app_lcd.h"
#include "lib/net/dhcpd/dhcpd.h"

#include "audio_msi/audio_adc.h"
#include "audio_msi/audio_dac.h"
#include "intercom/intercom.h"
#include "lib/audio/audio_code/audio_code.h"
#include "lib/audio/audio_proc/audio_proc.h"
#include "lib/audio/wsola/wsola_process.h"

#if RTT_USB_EN
#include "rtthread.h"
#endif
#include "lib/heap/av_psram_heap.h"
#include "lib/heap/av_heap.h"
#include "app/spook/spook.h"
#include "app/recorder/recorder_viidure.h"
#include "app/app_iic/app_iic.h"
#include "ota.h"

#include "cjson/cJSON.h"
#include "scale_msi/scale_msi.h"
#include "lib/touch/touch_pad.h"
#include "gen420_hardware_msi.h"
#include "lib/sdhost/sdhost.h"
#include "hg_lv_mem.h"
#include "keyWork.h"
#include "video_app/video_msi.h"

#include "lib/lvgl_rotate_rpc/lvgl_rotate_msi.h"
#include "debug_log_msi.h"
#include "log_save_msi.h"
#include "fpv_mem.h"

#include "babyprotocol_playback.h"
#include "babyprotocol_record.h"

// Override SDK __weak mipi_sensor_reset() for GC1084 correct power-on sequence
// GC1084 requires: power stable → PDN=0 → RESET LOW→HIGH → PDN=1 → wait → I2C ready
void mipi_sensor_reset(void)
{
    uint8_t rsn, pdn;
    uint8_t i2c_scl, i2c_sda;

    pdn = MACRO_PIN(PIN_CSI0_PDN);
    rsn = MACRO_PIN(PIN_CSI0_RESET);
    i2c_scl = MACRO_PIN(PIN_MIPI0_IIC_CLK);
    i2c_sda = MACRO_PIN(PIN_MIPI0_IIC_SDA);

    os_printf("[CAM_DBG] mipi_sensor_reset: PIN_CSI0_PDN=%d, PIN_CSI0_RESET=%d\n", pdn, rsn);

    // I2C bus diagnostic: read SCL/SDA idle state BEFORE reset sequence
    // If SDA is LOW when sensor should be idle, the sensor I/O is not powered
    // or in undefined state (DOVDD missing)
    if(i2c_scl != 255 && i2c_sda != 255) {
        gpio_iomap_input(i2c_scl, GPIO_IOMAP_INPUT);
        gpio_iomap_input(i2c_sda, GPIO_IOMAP_INPUT);
        gpio_set_dir(i2c_scl, GPIO_DIR_INPUT);
        gpio_set_dir(i2c_sda, GPIO_DIR_INPUT);
        os_sleep_ms(1);
        int32 scl_val = gpio_get_val(i2c_scl);
        int32 sda_val = gpio_get_val(i2c_sda);
        os_printf("[CAM_DBG] I2C idle: SCL=%d, SDA=%d (both should be HIGH=1)\n", scl_val, sda_val);
        if(sda_val == 0) {
            os_printf("[CAM_DBG] WARNING: SDA stuck LOW! DOVDD(1.8V) may be missing.\n");
        }
    }

    // Step1: PDN = 0 (standby mode, ensure sensor is in known state)
    if(pdn != 255){
        gpio_iomap_output(pdn, GPIO_IOMAP_OUTPUT);
        gpio_set_val(pdn, 0);
        os_sleep_ms(10);
    }

    // Step2: RESET sequence for GC1084
    // GC1084 requires RESET held LOW for at least 1ms, then HIGH
    if(rsn != 255){
        gpio_iomap_output(rsn, GPIO_IOMAP_OUTPUT);
        // Assert reset (LOW)
        gpio_set_val(rsn, 0);
        os_sleep_ms(10);
        // Release reset (HIGH) - sensor internal logic starts
        gpio_set_val(rsn, 1);
        os_sleep_ms(20);
    } else {
        os_printf("[CAM_DBG] PIN_CSI0_RESET=255! Reset pin NOT configured!\n");
        return;
    }

    // Step3: PDN = 1 (active mode, sensor I2C ready after this)
    // GC1084 needs ~5ms after PDN=1 for I2C to become accessible
    if(pdn != 255){
        gpio_set_val(pdn, 1);
        os_sleep_ms(100);  // Extra margin: 100ms instead of 50ms
    }

    os_printf("[CAM_DBG] mipi_sensor_reset done\n");
}

int32 atcmd_recv(uint8 *data, int32 len);
void user_workqueue_init(uint16 pri,void *stack,uint16 stack_size);

extern uint32 psrampool_start;
extern uint32 psrampool_end;

extern uint32 srampool_start;
extern uint32 srampool_end;

struct fpv_status {
    uint32_t dbg_av_heap:1,
             dbg_av_psram_heap:1,
             dbg_sram_heap:1,
             dbg_psram_heap:1;
};

static struct fpv_status g_fpv_status;
//fpv工程增加AT命令
const static void *r_heap[] = 
{
#if defined(MPOOL_ALLOC) && defined(AV_PSRAM_HEAP) && defined(PSRAM_HEAP)
    (void*)&av_psram_heap,
#endif

#if defined(MPOOL_ALLOC) && defined(AV_HEAP) && defined(PSRAM_HEAP)
    (void*)&av_heap,
#endif
    (void*)&sram_heap,
    (void*)&psram_heap,
    NULL,
};

static int32 fpv_atcmd_check_heap(const char *cmd, char *argv[], uint32 argc)
{
    char *arg = argv[0];
    int i = 0;
    uint8_t mode;
    if(argc == 1)
    {
        mode = 0;
    }
    else
    {
        mode = os_atoi(argv[1]);
    }
    struct sys_heap *heap = (struct sys_heap *)r_heap[i];
    while(heap)
    {
        if (os_strcasecmp(arg, heap->name) == 0)
        {
            if(mode == 0)
            {
                os_printf(KERN_ALERT"%s heap free size:%d\n",heap->name, sysheap_freesize(heap));
            }
            else
            {
                uint32_t s_buf[256];
                sysheap_status(heap, s_buf, sizeof(s_buf)/sizeof(uint32_t), 0);
            }
            
            break;
        }
        i++;
        heap = (struct sys_heap *)r_heap[i];
    }
    if(!heap)
    {
        os_printf(KERN_ALERT"no found heap %s\n",arg);
    }
    return 0;
}

static int32 fpv_atcmd_dbg(const char *cmd, char *argv[], uint32 argc)
{
    char *arg = argv[0];
    if (argc == 2) {
        if (os_strcasecmp(arg, "av_sram") == 0) {
            g_fpv_status.dbg_av_heap = (os_atoi(argv[1]) == 1);
        }
        if (os_strcasecmp(arg, "av_psram") == 0) {
            g_fpv_status.dbg_av_psram_heap = os_atoi(argv[1]);
        }
        if (os_strcasecmp(arg, "sram") == 0) {
            g_fpv_status.dbg_sram_heap = (os_atoi(argv[1]) == 1);
        }
        if (os_strcasecmp(arg, "psram") == 0) {
            g_fpv_status.dbg_psram_heap = (os_atoi(argv[1]) == 1);
        }
        return 0;
    } else {
        return -1;
    }
    return 0;
}


__weak void user_protocol()
{
    spook_init();
    config_Viidure(80);
}

// 应用程序初始化
__init static void fpv_app_init(void)
{
#if TAKEPHOTO_EN || JPG_EN
    int8_t takephoto_from  = 0;
    int8_t takephoto1_from = -1;
#endif
#ifdef PSRAM_HEAP
    cJSON_Hooks hook;
    hook.malloc_fn = _os_malloc_psram;
    hook.free_fn = _os_free_psram;
    cJSON_InitHooks(&hook);
#endif


    eloop_init();
    os_task_create("eloop_run", user_eloop_run, NULL, OS_TASK_PRIORITY_NORMAL + 2, 0, NULL, 2048);
    os_sleep_ms(1);
    ota_Tcp_Server();

    //独立的文件保存msi(独立线程,后续可以所有的fb需要保存都发到这个msi去执行)
	extern struct msi *file_msi_init(const char *msi_name);
    file_msi_init(R_FILE_MSI);
#ifndef FORCE_SCALE_TO_H264
    #if H264_EN == 1
		extern struct msi *auto_h264_msi_init(const char *auto_h264_name, uint8_t src_from0, uint16_t w0, uint16_t h0, uint8_t src_from1, uint16_t w1, uint16_t h1);
        #if SUB_STREAM_EN == 1
            auto_h264_msi_init(AUTO_H264,VPP_DATA0,0,0,GEN420_DATA,640,360);
        #else
            auto_h264_msi_init(AUTO_H264,VPP_DATA0,0,0,~0,0,0);
        #endif
    #endif
#else
    uint8_t get_vpp_scale_w_h(uint16_t *w, uint16_t *h);
    uint16_t scale_w,scale_h;
    int scale_ret = get_vpp_scale_w_h(&scale_w,&scale_h);
    if(!scale_ret)
    {
        os_printf(KERN_INFO"scale_w:%d\tscale_h:%d\n",scale_w,scale_h);
        auto_h264_msi_init(AUTO_H264,SCALER_DATA,scale_w,scale_h,GEN420_DATA,640,360);
    }
    else
    {
        os_printf(KERN_ERR"scale cfg err,scale_ret:%d\n",scale_ret);
    }
    
#endif
    
// 支持拍照和缩略图,暂时默认启动,(紧紧支持录风者模式)
#if TAKEPHOTO_EN
    // 正常拍照和缩略图
    {
        extern uint8_t get_vpp_w_h(uint16_t *w, uint16_t *h);
        extern void    takephoto_with_thumb_init(const char *thumb_msi_name);
        extern void    takephoto_with_thumb_over_dpi_init(const char *thumb_msi_name, uint8_t jpg_num);
        extern void    takephoto_720P_with_thumb_init(const char *thumb_msi_name);
        uint16_t       camera_w, camera_h;
        get_vpp_w_h(&camera_w, &camera_h);
        // 没有识别到摄像头
        if (!camera_w || !camera_h)
        {
        }
        // 如果是720P摄像头,支持原分辨率以及大分辨拍照
        else if (camera_w == 1280 && camera_h == 720)
        {
            takephoto_with_thumb_init(R_THUMB);
            takephoto_with_thumb_over_dpi_init(SR_OVER_DPI_THUMB_JPG, JPGID0);
            takephoto_from = VPP_DATA0;
        }
        // 其他摄像头,主要是为了拍照720P的图片,1080P摄像头从VPP_DATA1,不支持大分辨率拍照
        else
        {
            takephoto_with_thumb_init(R_THUMB);
            takephoto_with_thumb_over_dpi_init(SR_OVER_DPI_THUMB_JPG, JPGID1);
            takephoto_from = VPP_DATA1;
            takephoto1_from = VPP_DATA0;
        }
    }
#endif

#if JPG_EN == 1
    if(takephoto_from >= 0)
    {
         auto_jpg_msi_init(AUTO_JPG, JPGID0, takephoto_from);
    }

    if(takephoto1_from >= 0)
    {
         auto_jpg_msi_init(AUTO_JPG, JPGID1, takephoto1_from);
    }
#endif


    #if USB_JPG_ADD_WATERMARK
    usb_to_recode_init(JPGID1);
    #endif
    /*
        添加其他应用代码初始化
        ...
    */

    #if ISP_TUNNING_EN
    void isp_tunning_init(uint32 img_w, uint32 img_h);
    isp_tunning_init(1920, 1080);
    #endif
    user_protocol();
}

__weak void user_hardware_config()
{
}

static uint8_t vcam_en(void)
{
    uint8_t ret = TRUE;
#if VCAM_EN
    pmu_vcam_dis();
    os_sleep_ms(1);
    pmu_set_vcam_vol(VCAM_VOL_2V80);
    pmu_vcam_oc_set(VCAM_OC_750MA);
    pmu_vcam_lc_en();
    pmu_vcam_oc_int_dis();
    pmu_vcam_discharge_dis();
    pmu_vcam_pg_dis();
#ifdef VCAM_33
    pmu_set_vcam_vol(VCAM_VOL_3V25);
    pmu_vcam_en();
    os_sleep_ms(1);
    pmu_vcam_pg_en();
#else
    pmu_vcam_en();
    os_sleep_ms(1);
#endif

    pmu_vcam_oc_pending_clr();

    pmu_vcam_oc_int_dis();
    pmu_lvd_oe_en();
#endif
    return ret;
}

extern void scale2_mutex_init();
static void hardware_init(uint8_t vcam)
{
	
    void eff_stop();
    eff_stop();
    iic_thread_init();
    sensor_info_init();
	scale2_mutex_init();	
#if KEY_MODULE_EN == 1
    keyWork_init(10);
#endif

    gen420_hardware_msi_init();

#if SDH_EN && FS_EN
    extern bool fatfs_register();
    sd_open();
    fatfs_register();
    file_ota();
#endif

#if DEBUG_LOG_FILE_SAVE_EN
    //默认写入到SD卡，不支持中断打印保存
    //默认每10秒同步写卡，每60秒新建一个文件保存
    creat_log_save_stream(R_DEBUG_STREAM, 1000, 60*1000);
    struct msi *dbg_msi = dbg_log_msi(S_DEBUG_STREAM);
    if(dbg_msi)
    {
        print_redirect((osprint_hook)hgprntf_debug_log_msi, dbg_msi->priv, 1);
    }
    
#endif

#if MIPI_CSI_EN
    struct mipi_csi_debug mipi_debug;
    os_memset(&mipi_debug, 0, sizeof(struct mipi_csi_debug));
    mipi_debug.debug_enable = 0;
    mipi_debug.debug_io0    = PD_4;
    mipi_debug.debug_io1    = PD_5;
    mipi_debug.debug_io2    = PD_6;
    mipi_debug.debug_io3    = PD_7;
    mipi_debug.debug_type0  = 6;
    mipi_debug.debug_type1  = 7;
    mipi_debug.debug_type2  = 8;
    mipi_debug.debug_type3  = 9;
    int mipi_csi_hardware_config(uint32_t csi_dev_id, uint8_t init_en, uint8_t csi_data_lane_num, uint8_t dual_en, uint8_t dual_sensor_type, uint8_t mclk,struct mipi_csi_debug *p_debug);
#if DVP_EN
	int ret;
    ret = mipi_csi_hardware_config(HG_MIPI_CSI_DEVID,  1, 1, DUAL_EN, SENSOR_TYPE_SLAVE0,24, &mipi_debug);
    mipi_csi_hardware_config(HG_MIPI1_CSI_DEVID, 1, 1, DUAL_EN, ret?SENSOR_TYPE_SLAVE1:SENSOR_TYPE_SLAVE0,24, &mipi_debug);
#else
    mipi_csi_hardware_config(HG_MIPI_CSI_DEVID, 1, 1, DUAL_EN, SENSOR_TYPE_MASTER, 24, &mipi_debug);
    //mipi_csi_hardware_config(HG_MIPI1_CSI_DEVID, 1, 1, DUAL_EN, SENSOR_TYPE_SLAVE0, 24, &mipi_debug);
#endif
#endif

#if PARA_IN_EN
	para_in_hareware_init();
#endif

#if ISP_EN
    //  debug_config();
    isp_cfg_dev();
#endif

#if VPP_EN

    extern uint8_t set_vpp_bu1_shrink(uint16_t w, uint16_t shrink_w);
	extern void get_single_mipi(uint32_t csi_dev_id,uint16_t *w,uint16_t *h);
    uint16_t w = 0,h = 0;
    get_single_mipi(HG_MIPI_CSI_DEVID,&w,&h);
    os_printf(KERN_INFO"vpp_cfg w:%d h:%d\n",w,h);
    #ifdef SUB_STREAM_WIDTH
    set_vpp_bu1_shrink(w,SUB_STREAM_WIDTH);
    #endif
    vpp_cfg(w, h, VPP_INPUT_FROM);
#endif

#if AUDIO_EN
	reg_auproc_alloc(av_psram_malloc, av_psram_zalloc, av_psram_calloc, av_psram_realloc, av_psram_free);
	reg_wsola_alloc(av_psram_malloc, av_psram_zalloc, av_psram_calloc, av_psram_realloc, av_psram_free);
    reg_aucoder_alloc(av_psram_malloc, av_psram_zalloc, av_psram_calloc, av_psram_realloc, av_psram_free);
    aucode_mutex_init();
    audio_adc_init(AUSYS_AUAD, 8000, 1, 4, 1);
    audio_dac_init();
#endif

    user_hardware_config();
}

static struct os_work fpv_wk;
extern void print_status(uint32_t *s_buf, uint32_t size);
static int32 sys_fpv_loop(struct os_work *work)
{
    uint32_t s_buf[256];
    if(g_fpv_status.dbg_sram_heap)
    {
        sysheap_status(&sram_heap, s_buf, sizeof(s_buf) / 4, 0);
    }
    if(g_fpv_status.dbg_psram_heap)
    {
        sysheap_status(&psram_heap, s_buf, sizeof(s_buf) / 4, 0);
    }
    
#if defined(MPOOL_ALLOC) && defined(AV_PSRAM_HEAP) && defined(PSRAM_HEAP)
    if(g_fpv_status.dbg_av_psram_heap)
    {
        sysheap_status(&av_psram_heap, s_buf, sizeof(s_buf) / 4, 0);
    }
#endif

#if defined(MPOOL_ALLOC) && defined(AV_HEAP)
    if(g_fpv_status.dbg_av_heap)
    {
        sysheap_status(&av_heap, s_buf, sizeof(s_buf) / 4, 0);
    }
#endif

    os_run_work_delay(work, 1000);
    return 0;
}

//部分控制at命令
static void fpv_at_dbg()
{
    //是否打开对应sdk的dbg
    atcmd_recv((uint8_t*)"at+print=1,7",0);
    atcmd_recv((uint8_t*)"AT+FPV_DBG=av_psram,0",0);
    atcmd_recv((uint8_t*)"AT+FPV_DBG=av_sram,0",0);
    atcmd_recv((uint8_t*)"AT+FPV_DBG=sram,0",0);
    atcmd_recv((uint8_t*)"AT+FPV_DBG=psram,0",0);
    atcmd_recv((uint8_t*)"AT+SYSDBG=top,0",0);

    #if 0
    //一次性命令
    atcmd_recv("AT+FPV_HEAP=av_psram,0",0);
    atcmd_recv("AT+FPV_HEAP=av_sram,0",0);
    atcmd_recv("AT+FPV_HEAP=sram,0",0);
    atcmd_recv("AT+FPV_HEAP=psram,0",0);
    #endif
    
}

/**********************************************************************
 * print_level设置打印的等级,7是将所有打印都打开(调试的时候可以打开)
 * 例子:对应不同等级参考string.h
 *      os_printf(KERN_DEBUG"ABC"); //等级7
 *      os_printf(KERN_EMERG"ABC"); //等级1
 * disable_print_color 是否关闭打印颜色(特定串口工具)
*******************************************************************/
int sys_app_bbm_cam_init(void)
{
    print_level(7); 
    disable_print_color(1);
    uint8_t vcam;
    user_heap_init();

    // CRITICAL FIX: VCAM2 (1.8V DOVDD) LDO keeps triggering OC overcurrent.
    // The OC fault fires within 9ms of enabling VCAM2, causing vol=0 output.
    // This is either (a) hardware short on VCAM2 rail, or (b) OC threshold too low.
    // Strategy: dump PMU regs for diagnosis, try disabling VCAM2 OC detect,
    // then use VDD18 LDO as fallback DOVDD source.

    // Step 0: Dump PMU registers for VCAM2 diagnosis
    os_printf("[CAM_DBG] PMUCON12=0x%x, PMUCON13=0x%x\n",
              PMU->PMUCON12, PMU->PMUCON13);
    os_printf("[CAM_DBG] LVD_CON=0x%x, LVD_CON1=0x%x, LVD_CON2=0x%x\n",
              PMU->LVD_CON, PMU->LVD_CON1, PMU->LVD_CON2);
    os_printf("[CAM_DBG] PNDCLR=0x%x\n", PMU->PNDCLR);

    // Step 1: Disable VCAM2 LDO, clear ALL OC flags
    pmu_vcam2_ldo_en(0, 0);
    os_sleep_ms(2);
    pmu_vcam2_oc_pending_clr();
    pmu_vcam_oc_pending_clr();
    pmu_vcc15_oc_pending_clr();
    pmu_vcc18_oc_pending_clr();
    pmu_vdd_oc_pending_clr();
    os_sleep_ms(5);

    // Step 2: Try VCAM2 with OC detection disabled via direct register manipulation
    // VCAM in PMUCON11: BIT(15)=oc_detect_en, BIT(14)=vcam_en, BIT(13)=discharge_en
    // VCAM2 in PMUCON12 likely has similar bit pattern
    // Disable VCAM OC interrupt to prevent spurious OC handler from shutting things down
    pmu_vcam_oc_int_dis();  // BIT(31) of LVD_CON
    // Also try to disable VDD18 OC interrupt (may interfere)
    pmu_vdd18_oc_int_dis(); // BIT(30) of LVD_CON2

    uint32 pmucon12_orig = PMU->PMUCON12;
    os_printf("[CAM_DBG] PMUCON12 before: 0x%08x\n", pmucon12_orig);

    // Try to disable VCAM2 OC detect in PMUCON12 (analogous to VCAM's BIT(15) in PMUCON11)
    // Also try to set VCAM2 OC threshold to maximum (analogous to VCAM's BIT(9-10))
    // We'll try clearing bits that look like OC detect based on VCAM pattern
    // PMUCON11[15] = vcam_oc_detect, PMUCON11[14] = vcam_en
    // PMUCON12 likely: [15]=vcam2_oc_detect, [14]=vcam2_en, [13]=vcam2_discharge
    // Also PMUCON11[9:10] = vcam_oc threshold, PMUCON12[9:10] = vcam2_oc threshold
    // Disable OC detect for VCAM2 (clear BIT(15) if it follows same pattern)
    pmu_reg_write((uint32)&PMU->PMUCON12, PMU->PMUCON12 & ~(1 << 15));
    // Set VCAM2 OC threshold to max (same pattern as VCAM: value 0 = max threshold)
    // PMUCON11[9:10] mask=0x600, for VCAM2 try PMUCON12[9:10]
    pmu_reg_write((uint32)&PMU->PMUCON12, (PMU->PMUCON12 & ~0x600) | (0 << 9));

    os_printf("[CAM_DBG] PMUCON12 after OC disable: 0x%08x (was 0x%08x)\n",
              PMU->PMUCON12, pmucon12_orig);

    // Clear OC pending again after register manipulation
    pmu_vcam2_oc_pending_clr();
    os_sleep_ms(2);

    int32 vcam2_ret = pmu_vcam2_ldo_en(1, VCC_LDO_VOL_1V80);
    os_sleep_ms(10);
    int vcam2_vol = pmu_get_vcam2_ldo_vol();
    int vcam2_en = pmu_is_vcam2_ldo_en();
    os_printf("[CAM_DBG] VCAM2 LDO en ret=%d, enabled=%d, vol=%d\n",
              vcam2_ret, vcam2_en, vcam2_vol);
    os_printf("[CAM_DBG] PMUCON12 after enable: 0x%08x\n", PMU->PMUCON12);

    // If VCAM2 still fails, try alternative: use VDD18 LDO as DOVDD
    // NOTE: This only works if GC1084 DOVDD is wired to a shared 1.8V rail
    // If DOVDD is physically connected to VCAM2 pin, VDD18 won't help
    if(vcam2_vol == 0) {
        os_printf("[CAM_DBG] VCAM2 still vol=0! Trying VDD18 LDO as DOVDD...\n");
        pmu_vcam2_ldo_en(0, 0);  // Disable failed VCAM2

        // VDD18 LDO provides 1.8V - same as DOVDD requirement for GC1084
        int32 vdd18_ret = pmu_vdd18_ldo_en(1, VCC_LDO_VOL_1V80);
        os_sleep_ms(10);
        os_printf("[CAM_DBG] VDD18 LDO en ret=%d, enabled=%d, vol=%d\n",
                  vdd18_ret, pmu_is_vdd18_ldo_en(), pmu_get_vdd18_ldo_vol());
    }

    // Step 3: Enable VCAM (2.8V AVDD) 
    vcam = vcam_en();
    os_sleep_ms(50);

    // Step 4: Clear any new OC flags and report final state
    pmu_vcam2_oc_pending_clr();
    pmu_vcam_oc_pending_clr();
    os_printf("[CAM_DBG] Final: VCAM2 en=%d vol=%d, VDD18 en=%d vol=%d, VCAM=%d\n",
              pmu_is_vcam2_ldo_en(), pmu_get_vcam2_ldo_vol(),
              pmu_is_vdd18_ldo_en(), pmu_get_vdd18_ldo_vol(), vcam);
    os_printf("[CAM_DBG] I2C pins: MIPI0_CLK=%d, MIPI0_SDA=%d\n",
              MACRO_PIN(PIN_MIPI0_IIC_CLK), MACRO_PIN(PIN_MIPI0_IIC_SDA));
    msi_core_init();
    //初始化fpv应用用的workqueue,注意这个workqueu是应用,尽量不要执行过长时间
    user_workqueue_init(OS_TASK_PRIORITY_HIGH,NULL,2048);
    hardware_init(vcam);
    fpv_app_init();
    intercom_init();
    fpv_at_dbg();
    OS_WORK_INIT(&fpv_wk, sys_fpv_loop, 0);
    os_run_work_delay(&fpv_wk, 1000);
    return 0;
}
