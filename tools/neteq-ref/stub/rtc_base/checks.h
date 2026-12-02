#pragma once
#ifdef __cplusplus
#include <cstdlib>
#include <sstream>
struct RtcNullStream { template <typename T> RtcNullStream& operator<<(const T&) { return *this; } };
#define RTC_CHECK(c) if (!(c)) std::abort(); else RtcNullStream()
#define RTC_CHECK_GE(a, b) RTC_CHECK((a) >= (b))
#define RTC_DCHECK(c) if (true) {} else RtcNullStream()
#else
#include <stddef.h>
#include <stdlib.h>
#define RTC_DCHECK(c)
#endif
#define RTC_DCHECK_EQ(a, b) RTC_DCHECK((a) == (b))
#define RTC_DCHECK_NE(a, b) RTC_DCHECK((a) != (b))
#define RTC_DCHECK_LE(a, b) RTC_DCHECK((a) <= (b))
#define RTC_DCHECK_LT(a, b) RTC_DCHECK((a) < (b))
#define RTC_DCHECK_GE(a, b) RTC_DCHECK((a) >= (b))
#define RTC_DCHECK_GT(a, b) RTC_DCHECK((a) > (b))
#define RTC_DCHECK_NOTREACHED()

#ifdef __cplusplus
#define RTC_CHECK_LE(a, b) RTC_CHECK((a) <= (b))
#define RTC_CHECK_GT(a, b) RTC_CHECK((a) > (b))
namespace webrtc { template <typename T> constexpr T CheckedDivExact(T a, T b) { return a / b; } }
using webrtc::CheckedDivExact;
#endif
