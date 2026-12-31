#pragma once

typedef int esp_err_t;

#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103

/* On the chip a failed check aborts and the chip restarts. Here it ends the test. */
void mock_abort(const char *what, const char *file, int line) __attribute__((__noreturn__));

#define ESP_ERROR_CHECK(x)                                    \
    do {                                                      \
        if ((x) != ESP_OK) {                                  \
            mock_abort("ESP_ERROR_CHECK(" #x ")", __FILE__, __LINE__); \
        }                                                     \
    } while (0)
