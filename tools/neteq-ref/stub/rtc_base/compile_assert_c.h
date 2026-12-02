#pragma once
#ifdef __cplusplus
#define RTC_COMPILE_ASSERT(e) static_assert(e, #e)
#else
#define RTC_COMPILE_ASSERT(e) _Static_assert(e, #e)
#endif
