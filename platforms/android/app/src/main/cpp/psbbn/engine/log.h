#pragma once
#ifdef __ANDROID__
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "psbbn", __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "psbbn", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "psbbn", __VA_ARGS__)
#else
#include <cstdio>
#define LOGI(...) (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
#define LOGW(...) (fprintf(stderr, "W: " __VA_ARGS__), fputc('\n', stderr))
#define LOGE(...) (fprintf(stderr, "E: " __VA_ARGS__), fputc('\n', stderr))
#endif
