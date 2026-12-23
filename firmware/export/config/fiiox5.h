/*
 * Target configuration for the first-generation FiiO X5.
 */

#define MODEL_NAME   "FiiO X5"
#define MODEL_NUMBER 125

#define HAVE_FAT16SUPPORT
#define HAVE_QUICKSCREEN
#define HAVE_TAGCACHE
#define HAVE_VOLUME_IN_LIST
#define HAVE_ALBUMART
#define HAVE_BMP_SCALING
#define HAVE_JPEG

#define LCD_WIDTH  400
#define LCD_HEIGHT 360
#define LCD_DEPTH  16
#define LCD_PIXELFORMAT RGB565
#define LCD_DPI 167
#define HAVE_LCD_COLOR

/* The ten steps of the stock firmware */
#define HAVE_BACKLIGHT
#define HAVE_BACKLIGHT_BRIGHTNESS
#define MIN_BRIGHTNESS_SETTING      1
#define MAX_BRIGHTNESS_SETTING      10
#define DEFAULT_BRIGHTNESS_SETTING  10
#define CONFIG_BACKLIGHT_FADING BACKLIGHT_FADING_SW_HW_REG

#define CONFIG_KEYPAD FIIO_X5_PAD
#define HAVE_HOTKEY

#ifndef BOOTLOADER
#define CONFIG_RTC RTC_JZ4760
#endif

#define CODEC_SIZE 0x100000
#define PLUGIN_BUFFER_SIZE 0x100000

#define HAVE_PCM1792_CODEC
#define CODEC_SLAVE
#define HAVE_SW_TONE_CONTROLS

/* v118 extends the two validated clock families to double-rate PCM while
 * retaining the established 16-bit stereo transport. */
#define HW_SAMPR_CAPS (SAMPR_CAP_44 | SAMPR_CAP_48 | \
                       SAMPR_CAP_88 | SAMPR_CAP_96)

#define AB_REPEAT_ENABLE

#define BATTERY_CAPACITY_DEFAULT 3700
#define BATTERY_CAPACITY_MIN     3000
#define BATTERY_CAPACITY_MAX     4000
#define BATTERY_CAPACITY_INC      100

#define CONFIG_BATTERY_MEASURE VOLTAGE_MEASURE

/* Charging is controlled by the stock AXP192 setup and only monitored here. */
#define CONFIG_CHARGING CHARGING_MONITOR
#define HAVE_USB_POWER

/* Hold Power to switch off; allowed on USB power too. */
#define HAVE_SW_POWEROFF
#define HAVE_POWEROFF_WHILE_CHARGING

#define CFG_EXTAL 12000000

#define HAVE_MULTIDRIVE
#if !defined(BOOTLOADER) && !defined(SIMULATOR)
/* Two slots, and a drive on the USB socket */
#define CONFIG_STORAGE (STORAGE(0, SD) | STORAGE(1, USB))
#define NUM_DRIVES 3
#else
#define CONFIG_STORAGE STORAGE(0, SD)
#define NUM_DRIVES 2
#endif
#define HAVE_FLASH_STORAGE

#ifndef BOOTLOADER
#define HAVE_HOTSWAP
#define HAVE_HOTSWAP_STORAGE_AS_MAIN
#endif

#ifndef SIMULATOR
/* The LCD driver slides screens itself and tells the time in frames */
#define HAVE_LCD_SLIDE
#define HAVE_LCD_UPDATE_RECTS
/* The panel goes off this long after the backlight */
#define HAVE_LCD_SLEEP
#define LCD_SLEEP_TIMEOUT (5*HZ)
#define HAVE_LIST_ANIMATION

#define CONFIG_CPU JZ4760B

#define CPUFREQ_MAX    480000000
#define CPUFREQ_MIN    192000000
#define CPUFREQ_NORMAL CPUFREQ_MIN
#define CPUFREQ_DEFAULT CPUFREQ_MAX
#define CPU_FREQ        CPUFREQ_MAX

#define CONFIG_I2C I2C_JZ47XX

#define CONFIG_LCD LCD_FIIOX5

/*
 * LCD bring-up stages:
 * 1 = controller, panel power/reset, and backlight; no panel commands/pixels
 * 2 = panel initialization and backlight; no framebuffer updates
 * 3 = full panel initialization and PIO framebuffer updates
 */
#define FIIO_X5_LCD_BRINGUP_STAGE 3
#define FIIO_X5_LCD_GPIO_BITBANG
#define FIIO_X5_SYSTEM_METERS

/* USB runs on the X5's own stack, fiio_x5/usbstack, not on usbstack/ */
#define FIIO_X5_PODBOX_USB

#ifndef BOOTLOADER
#define FIIO_X5_FULL_FIRMWARE
#define FIIO_X5_HWSTUB_RECOVERY
#define FIIO_X5_ALLOW_NO_STORAGE
#define FIIO_X5_NO_INIT_RELOCATION
#endif

#if !defined(BOOTLOADER) && defined(FIIO_X5_PODBOX_USB)
#define CONFIG_USBOTG USBOTG_JZ4760
#define HAVE_USBSTACK
#define USB_STATUS_BY_EVENT

/* Enumerate audio before storage/LCD bring-up while the board port is tested. */
#define FIIO_X5_USB_AUDIO_BRINGUP
/* Host attenuation remains in the host PCM path. UAC requests must never
 * write the player gain; the X5 volume keys remain the only DAC gain control. */
#define FIIO_X5_USB_FIXED_DAP_VOLUME
#define FIIO_X5_USB_AUDIO_UAC2
#define FIIO_X5_USB_AUDIO_HS_MICROFRAMES
#define FIIO_X5_USB_AUDIO_PREBUFFER_POLICY
/* Tell the host how fast to send, so that the two clocks cannot drift apart */
#define FIIO_X5_USB_AUDIO_ASYNC_FEEDBACK
#define FIIO_X5_USB_AUDIO_LIVE_DIAGNOSTICS
#define FIIO_X5_USB_HID_LINK
#define FIIO_X5_USB_RECORDING
/* Keep a log of how a host enumerates the DAC */
#define FIIO_X5_USB_LOG
#if !defined(FIIO_X5_USB_DAC_PROFILE) && \
    !defined(FIIO_X5_USB_COMBO_PROFILE) && \
    !defined(FIIO_X5_USB_COMBO_TRACE_PROFILE) && \
    !defined(FIIO_X5_USB_DEV_PROFILE)
#define FIIO_X5_USB_MODE_SELECTOR
#endif
#if defined(FIIO_X5_USB_MODE_SELECTOR)
#define FIIO_X5_USB_SERIAL_MONITOR
#elif defined(FIIO_X5_USB_DEV_PROFILE)
#define FIIO_X5_USB_SERIAL_DIAGNOSTICS
#define FIIO_X5_USB_SERIAL_MONITOR
#endif
#define HAVE_USB_DEVICE_VENDOR_REQUEST

/* The JZ4760 MUSB core has independent IN/OUT directions. DAC uses isochronous
 * OUT while the media-only HID/X5 Link interface uses interrupt IN. */
#define USB_HAS_ISOCHRONOUS
#define USB_HAS_INTERRUPT
#define TARGET_USB_AUDIO_DEFAULT 1
#define USB_AUDIO_ADAPTIVE_MODE
/* UAC2 adaptive OUT reserves one additional stereo audio slot. High speed
 * services every 125 us; full speed and endpoint allocation retain 1 ms. */
#define USB_AUDIO_HS_MAX_PACKET_SIZE 52
#define USB_AUDIO_FS_MAX_PACKET_SIZE 388
#define USB_AUDIO_MAX_PACKET_SIZE 388
#define USB_AUDIO_EP_ALLOC_MAX_PACKET_SIZE 388
#define USB_AUDIO_FEEDBACK_EP_ALLOC_MAX_PACKET_SIZE 4
#define USB_VENDOR_ID  0x0525
/* A fresh PID keeps Windows from reusing the cached descriptors of the older
 * profiles; 0xa4b6 was the adaptive one. */
#define FIIO_X5_USB_PID_DAC      0xa4c0
#define FIIO_X5_USB_PID_DEV      0xa4aa
#define FIIO_X5_USB_PID_FILES    0xa4af
#define FIIO_X5_USB_PID_CHARGE   0xa4ae
#ifdef FIIO_X5_USB_MODE_SELECTOR
#define USB_PRODUCT_ID FIIO_X5_USB_PID_DEV
#elif defined(FIIO_X5_USB_SERIAL_DIAGNOSTICS)
#define USB_PRODUCT_ID 0xa4aa
#elif defined(FIIO_X5_USB_COMBO_TRACE_PROFILE)
#define USB_PRODUCT_ID 0xa4ad
#elif defined(FIIO_X5_USB_COMBO_PROFILE)
#define USB_PRODUCT_ID 0xa4ac
#else
#define USB_PRODUCT_ID 0xa4a9
#endif
#define USB_NUM_ENDPOINTS 3
#define USB_DEVBSS_ATTR IBSS_ATTR
#endif

#define BOOTFILE_EXT "x5"
#define BOOTFILE     "rockbox." BOOTFILE_EXT
#define BOOTDIR      "/.rockbox"

#define INCLUDE_TIMEOUT_API
#define ICODE_ATTR_TREMOR_NOT_MDCT

#endif /* !SIMULATOR */

#define CONFIG_SDRAM_START 0x80004000

/* PodBox takes these iPod features for granted. What the player does not
 * have is a stub in podbox-fiio_x5.c, and hidden from the menus. */
#define HAVE_LCD_ENABLE
#define HAVE_SCROLLWHEEL
#define HAVE_WHEEL_ACCELERATION
#ifndef SIMULATOR
#define HAVE_WHEEL_CLICKS
#endif
#define WHEEL_ACCEL_START 270
#define WHEEL_ACCELERATION 3
#define HAVE_HEADPHONE_DETECTION
#define HAVE_USB_CHARGING_ENABLE
#define HAVE_ACCESSORY_SUPPLY
#define HAVE_LINEOUT_POWEROFF
#define HAVE_HARDWARE_CLICK
#define FIIO_X5_PODBOX_STUBS
#ifdef SIMULATOR
#define HAVE_LCD_SHUTDOWN
#define HAVE_LCD_SLEEP
#define HAVE_LCD_SLEEP_SETTING
#define CPU_FREQ 480000000 /* only the debug screens read it */
#endif
