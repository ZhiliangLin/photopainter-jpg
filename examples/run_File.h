#ifndef _RUN_FILE_H_
#define _RUN_FILE_H_

#include "DEV_Config.h"

#define fileNumber 100
#define fileLen 100

extern char pathName[];                         // 当前要显示的图片路径
extern int  scanFileNum;                        // 扫描到的图片数量

char sdTest(void);
void sdInitTest(void);

void run_mount(void);
void run_unmount(void);

void file_cat(void);

void sdScanDir(void);

char isFileExist(const char *path);
void setFilePath(void);

void fil2array(int index);                      // 把第 index 个文件名读进 pathName
void setFileIndex(int index);                   // 写 index.txt（供电脑控制用）
int  getFileIndex(void);                        // 读 index.txt（供电脑控制用）

void updatePathIndex(void);
void file_sort();

#endif
