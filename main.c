#include "EPD_Test.h"   // Examples
#include "run_File.h"

#include "led.h"
#include "waveshare_PCF85063.h" // RTC
#include "DEV_Config.h"

#include <time.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include "pico/stdio.h"
#include "pico/bootrom.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "ff.h"

extern const char *fileList;
extern char pathName[];

#define enChargingRtc 0

/*
Mode 0: Automatically get pic folder names and sort them
Mode 1: Automatically get pic folder names but not sorted
Mode 2: pic folder name is not automatically obtained, users need to create fileList.txt file and write the picture name in TF card by themselves
*/
#define Mode 0


float measureVBAT(void)
{
    float Voltage=0.0;
    const float conversion_factor = 3.3f / (1 << 12);
    uint16_t result = adc_read();
    Voltage = result * conversion_factor * 3;
    printf("Raw value: 0x%03x, voltage: %f V\n", result, Voltage);
    return Voltage;
}

void chargeState_callback(uint gpio, uint32_t events)
{
    if(DEV_Digital_Read(VBUS)) {
        if(!DEV_Digital_Read(CHARGE_STATE)) {  // is charging
            ledCharging();
        }
        else {  // charge complete
            ledCharged();
        }
    }
}

void run_display(Time_data Time, Time_data alarmTime, char hasCard)
{
    if(hasCard) {
        setFilePath();
        EPD_7in3f_display_BMP(pathName, measureVBAT());   // display bmp
    }
    else {
        EPD_7in3f_display(measureVBAT());
    }

    PCF85063_clear_alarm_flag();    // clear RTC alarm flag
    rtcRunAlarm(Time, alarmTime);  // RTC run alarm
}

/* ======================= PC 串口控制 ======================= */

static Time_data s_time  = {2024-2000, 3, 31, 0, 0, 0};
static Time_data s_alarm;
static char s_card = 0;         // SD 卡是否可用
static int  s_cur  = 0;         // 屏上当前显示第几张，0 = 还没显示过

static char s_line[80];
static int  s_len = 0;
static int  s_pending = -1;     // 从 CRLF 里多读出来、还没用掉的那个字符

// 统一的取字符入口：先看暂存，再问 stdio
static int usbGetChar(uint32_t us)
{
    if(s_pending >= 0) { int c = s_pending; s_pending = -1; return c; }
    return getchar_timeout_us(us);
}

// 不打印的电压读取（measureVBAT 会往串口刷屏）
static float readVBAT(void)
{
    const float conversion_factor = 3.3f / (1 << 12);
    return adc_read() * conversion_factor * 3;
}

static void usbShow(int n)
{
    if(!s_card || scanFileNum <= 0) {
        printf("ERR NOCARD\r\n");
        return;
    }
    if(n < 1) n = 1;
    if(n > scanFileNum) n = scanFileNum;

    printf("BEGIN SHOW %d\r\n", n);
    setFileIndex(n);                              // 先定好要刷哪一张
    run_display(s_time, s_alarm, s_card);         // 里面会 setFilePath + 刷屏
    s_cur = n;
    printf("OK SHOW %d %s\r\n", n, pathName);
}

static void usbNext(void)
{
    if(!s_card || scanFileNum <= 0) { printf("ERR NOCARD\r\n"); return; }
    int n = (s_cur == 0) ? getFileIndex() : s_cur + 1;
    if(n > scanFileNum || n < 1) n = 1;
    usbShow(n);
}

static void usbPrev(void)
{
    if(!s_card || scanFileNum <= 0) { printf("ERR NOCARD\r\n"); return; }
    int n = (s_cur <= 1) ? scanFileNum : s_cur - 1;
    usbShow(n);
}

static void usbList(void)
{
    printf("OK LIST %d\r\n", scanFileNum);
    for(int i = 1; i <= scanFileNum; i++) {
        fil2array(i);
        printf("%d %s\r\n", i, pathName);
        watchdog_update();
    }
    printf("END\r\n");
}

static void usbInfo(void)
{
    printf("OK INFO count=%d index=%d cur=%d vbat=%.2f card=%d\r\n",
           scanFileNum, getFileIndex(), s_cur, readVBAT(), s_card);
}

/* ---------------- 电脑通过 USB 发图，直接写进 SD 卡 ---------------- */

static UBYTE s_upbuf[4096];

// 收完裸二进制后，输入缓冲里可能残留/重复 1 个字节。
// 必须在打印 OK/ERR 之前排空，否则它会被当成下一条命令的首字符。
static void drainInput(uint32_t ms)
{
    s_pending = -1;
    while(getchar_timeout_us(ms * 1000) != PICO_ERROR_TIMEOUT) {
        watchdog_update();
    }
}

// 卡是热插拔的：没卡时收到任何命令都重试一次初始化，插上卡不用重启相框
static char cardReinit(void)
{
    if(s_card) return 1;
    if(sdTest() != 0) return 0;         // 还是没卡
    s_card = 1;
    if(Mode == 0) {
        sdScanDir();
        file_sort();
    }
    else if(Mode == 1) {
        sdScanDir();
    }
    else {
        file_cat();
    }
    printf("OK CARD count=%d\r\n", scanFileNum);
    return 1;
}

static void usbRescan(void)
{
    if(!s_card) { printf("ERR NOCARD\r\n"); return; }
    sdScanDir();
    file_sort();
    printf("OK RESCAN count=%d\r\n", scanFileNum);
}

// 上传：PUT <路径> <字节数>，紧接着是原始二进制数据
static void usbPut(char *path, const char *argsz)
{
    if(!s_card) { printf("ERR NOCARD\r\n"); return; }
    if(*path == '\0' || argsz == NULL || *argsz == '\0') {
        printf("ERR USAGE PUT pic/001.jpg <bytes>\r\n");
        return;
    }

    long want = atol(argsz);
    if(want <= 0 || want > (4L * 1024 * 1024)) {
        printf("ERR SIZE\r\n");
        return;
    }

    printf("READY PUT %ld\r\n", want);

    run_mount();
    f_mkdir("pic");                 // 目录不在就建（已存在返回 FR_EXIST，忽略）
    FIL fil;
    FRESULT fr = f_open(&fil, path, FA_CREATE_ALWAYS | FA_WRITE);
    if(fr != FR_OK) {
        run_unmount();
        printf("ERR OPEN %d\r\n", fr);
        return;
    }

    long got = 0;
    int  fail = 0;
    while(got < want) {
        UINT chunk = (want - got) > (long)sizeof(s_upbuf) ? (UINT)sizeof(s_upbuf) : (UINT)(want - got);
        UINT n = 0;
        while(n < chunk) {
            int c = usbGetChar(3000000);           // 3 秒收不到就放弃
            if(c == PICO_ERROR_TIMEOUT) { fail = 1; break; }
            s_upbuf[n++] = (UBYTE)c;
        }
        if(fail) break;

        UINT bw = 0;
        fr = f_write(&fil, s_upbuf, n, &bw);
        if(fr != FR_OK || bw != n) { fail = 2; break; }
        got += n;
        watchdog_update();
    }
    drainInput(30);                 // 丢掉残留字节，别污染下一条命令
    FRESULT fc = f_close(&fil);     // 写满了/掉卡会在这里报错
    run_unmount();

    if(!fail && fc != FR_OK) fail = 3;
    if(fail) {
        printf("ERR PUT %ld/%ld code=%d\r\n", got, want, fail);
        return;
    }
    printf("OK PUT %s %ld\r\n", path, got);
}

static void usbDel(const char *path)
{
    if(!s_card) { printf("ERR NOCARD\r\n"); return; }
    if(*path == '\0') { printf("ERR USAGE DEL <path>\r\n"); return; }

    run_mount();
    FRESULT fr = f_unlink(path);
    run_unmount();

    if(fr == FR_OK) printf("OK DEL %s\r\n", path);
    else            printf("ERR DEL %d\r\n", fr);
}

static void usbHandle(char *line)
{
    char *p = line;
    char *arg;
    char *arg2;

    while(*p == ' ' || *p == '\t') p++;
    if(*p == '\0') return;

    cardReinit();       // 插卡后第一条命令就能认出来，不用重启

    arg = p;
    while(*arg && *arg != ' ' && *arg != '\t') arg++;
    if(*arg) {
        *arg++ = '\0';
        while(*arg == ' ' || *arg == '\t') arg++;
    }

    arg2 = arg;
    while(*arg2 && *arg2 != ' ' && *arg2 != '\t') arg2++;
    if(*arg2) {
        *arg2++ = '\0';
        while(*arg2 == ' ' || *arg2 == '\t') arg2++;
    }

    if(!strcasecmp(p, "SHOW")) {
        if(*arg == '\0') {
            printf("ERR USAGE SHOW 1-%d\r\n", scanFileNum);
            return;
        }
        usbShow(atoi(arg));
    }
    else if(!strcasecmp(p, "NEXT"))  usbNext();
    else if(!strcasecmp(p, "PREV"))  usbPrev();
    else if(!strcasecmp(p, "LIST"))  usbList();
    else if(!strcasecmp(p, "INFO"))  usbInfo();
    else if(!strcasecmp(p, "PING"))  printf("OK PONG\r\n");
    else if(!strcasecmp(p, "PUT"))   usbPut(arg, arg2);
    else if(!strcasecmp(p, "DEL"))   usbDel(arg);
    else if(!strcasecmp(p, "RESCAN")) usbRescan();
    else if(!strcasecmp(p, "BOOT")) {          // 直接进 BOOTSEL，省得手按 BOOT 键
        printf("OK BOOT\r\n");
        DEV_Delay_ms(120);
        reset_usb_boot(0, 0);
    }
    else if(!strcasecmp(p, "HELP"))  printf("OK HELP SHOW|NEXT|PREV|LIST|INFO|PING|PUT|DEL|RESCAN|BOOT\r\n");
    else                             printf("ERR UNKNOWN %s\r\n", p);
}

// 非阻塞地收 USB 串口数据，攒够一行就执行
static void usbPoll(void)
{
    int c;
    while((c = usbGetChar(0)) != PICO_ERROR_TIMEOUT) {
        if(c == '\r') {
            // 行尾是 CRLF：必须把 LF 也吃掉，否则它会变成后面裸数据的第一个字节
            int c2 = usbGetChar(20000);
            if(c2 != PICO_ERROR_TIMEOUT && c2 != '\n') s_pending = c2;
            if(s_len > 0) {
                s_line[s_len] = '\0';
                s_len = 0;
                usbHandle(s_line);
            }
        }
        else if(c == '\n') {
            if(s_len > 0) {
                s_line[s_len] = '\0';
                s_len = 0;
                usbHandle(s_line);
            }
        }
        else if(c == 0x08 || c == 0x7F) {   // 退格
            if(s_len > 0) s_len--;
        }
        else if(c >= 0x20 && s_len < (int)sizeof(s_line) - 1) {
            s_line[s_len++] = (char)c;
        }
    }
}

/* ========================================================== */

int main(void)
{
    Time_data Time = {2024-2000, 3, 31, 0, 0, 0};
    Time_data alarmTime = Time;
    // alarmTime.seconds += 10;
    // alarmTime.minutes += 30;
    alarmTime.hours +=24;
    char isCard = 0;

    s_alarm = alarmTime;
  
    // 250 MHz halves the JPEG decode time (~25 s -> ~12 s for a 12 MP photo)
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(10);
    set_sys_clock_khz(250000, true);

    printf("Init...\r\n");
    if(DEV_Module_Init() != 0) {  // DEV init
        return -1;
    }
    
    watchdog_enable(8*1000, 1);    // 8s
    DEV_Delay_ms(1000);
    PCF85063_init();    // RTC init
    rtcRunAlarm(Time, alarmTime);  // RTC run alarm
    gpio_set_irq_enabled_with_callback(CHARGE_STATE, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true, chargeState_callback);

    if(measureVBAT() < 3.1) {   // battery power is low
        printf("low power ...\r\n");
        PCF85063_alarm_Time_Disable();
        ledLowPower();  // LED flash for Low power
        powerOff(); // BAT off
        return 0;
    }
    else {
        printf("work ...\r\n");
        ledPowerOn();
    }

    if(!sdTest()) 
    {
        isCard = 1;
        if(Mode == 0)
        {
            sdScanDir();
            file_sort();
        }
        if(Mode == 1)
        {
            sdScanDir();
        }
        if(Mode == 2)
        {
            file_cat();
        }
        
    }
    else 
    {
        isCard = 0;
    }

    s_card = isCard;
    printf("READY card=%d count=%d\r\n", isCard, scanFileNum);

    if(!DEV_Digital_Read(VBUS)) {    // no charge state
        run_display(s_time, s_alarm, isCard);
    }
    else {  // charge state
        chargeState_callback(CHARGE_STATE, 0);
        while(DEV_Digital_Read(VBUS)) {
            // 电脑通过 USB 串口发命令：SHOW n / NEXT / PREV / LIST / INFO / PING
            usbPoll();

            #if enChargingRtc
            if(!DEV_Digital_Read(RTC_INT)) {    // RTC interrupt trigger
                printf("rtc interrupt\r\n");
                usbNext();
            }
            #endif

            if(!DEV_Digital_Read(BAT_STATE)) {  // KEY pressed
                printf("key interrupt\r\n");
                if(s_card) usbNext();
                else       run_display(s_time, s_alarm, 0);
                DEV_Delay_ms(300);
            }

            DEV_Delay_ms(20);   // 顺带喂狗
        }
    }
    
    printf("power off ...\r\n");
    powerOff(); // BAT off

    return 0;
}
