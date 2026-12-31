/*
 * Unity on the host. ESP-IDF's Unity component adds the form TEST_CASE("name", "[tags]"),
 * which registers a test by itself. This gives the host build the same form, so that a
 * test file reads the same here and in the test app for the board.
 */
#pragma once

typedef struct host_test {
    const char       *name;
    const char       *tags;
    const char       *file;
    int               line;
    void            (*fn)(void);
    struct host_test *next;
} host_test_t;

void host_test_register(host_test_t *test);

#define HOST_TEST_ID_(prefix, line) prefix##line
#define HOST_TEST_ID(prefix, line)  HOST_TEST_ID_(prefix, line)

#define TEST_CASE(name_, tags_)                                                          \
    static void HOST_TEST_ID(host_test_fn_, __LINE__)(void);                             \
    static void __attribute__((constructor)) HOST_TEST_ID(host_test_reg_, __LINE__)(void) \
    {                                                                                    \
        static host_test_t test = {name_, tags_, __FILE__, __LINE__,                     \
                                   HOST_TEST_ID(host_test_fn_, __LINE__), 0};            \
        host_test_register(&test);                                                       \
    }                                                                                    \
    static void HOST_TEST_ID(host_test_fn_, __LINE__)(void)
