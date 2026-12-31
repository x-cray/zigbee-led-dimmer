#pragma once

/* On the chip this puts a variable into the memory that survives deep sleep. Here it goes
 * into a section of its own, which mock_boot() keeps or loads afresh as the chip would. */
#ifdef __APPLE__
#define RTC_DATA_ATTR __attribute__((section("__DATA,mock_rtc")))
#else
#define RTC_DATA_ATTR __attribute__((section("mock_rtc")))
#endif
