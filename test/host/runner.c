/*
 * Runs the host tests with Unity.
 *
 * Every test runs in a process of its own, forked from this one before any test has run.
 * So each test finds the firmware as it is right after a reset, with all of its variables
 * at their start values, and a test that crashes or hangs does not take the others along.
 *
 *   host_tests                all tests
 *   host_tests cut-off dimmer tests with one of these words in their name, tags or file
 *   host_tests -v ...         also print the firmware's log of every test
 *   host_tests -l             list the tests
 *   host_tests -n ...         no processes: for a debugger, with one test picked
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "mock.h"
#include "mock_zigbee.h"
#include "unity.h"

#define TEST_TIMEOUT_S 30
#define EXIT_FAILED    1
#define EXIT_IGNORED   2

static host_test_t *s_first, *s_last;
static bool         s_verbose;

void host_test_register(host_test_t *test)
{
    if (s_last) {
        s_last->next = test;
    } else {
        s_first = test;
    }
    s_last = test;
}

void setUp(void)
{
    mock_reset();
    mock_zb_reset();
}

void tearDown(void)
{
    if (Unity.CurrentTestFailed || s_verbose) {
        printf("\n  the firmware's log in \"%s\":\n", Unity.CurrentTestName);
        mock_log_print();
    }
}

static bool selected(const host_test_t *test, int argc, char **argv)
{
    bool any_word = false;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            continue;
        }
        any_word = true;
        if (strstr(test->name, argv[i]) || strstr(test->tags, argv[i]) || strstr(test->file, argv[i])) {
            return true;
        }
    }
    return !any_word;
}

static void report(const host_test_t *test, const char *what)
{
    printf("%s:%d:%s:FAIL: %s\n", test->file, test->line, test->name, what);
}

int main(int argc, char **argv)
{
    bool list = false, in_process = false;
    for (int i = 1; i < argc; i++) {
        s_verbose  |= strcmp(argv[i], "-v") == 0;
        list       |= strcmp(argv[i], "-l") == 0;
        in_process |= strcmp(argv[i], "-n") == 0;
    }

    if (in_process) {
        UnityBegin("host tests");
        for (host_test_t *test = s_first; test; test = test->next) {
            if (selected(test, argc, argv)) {
                Unity.TestFile = test->file;
                UnityDefaultTestRun(test->fn, test->name, test->line);
            }
        }
        return UnityEnd();
    }

    int tests = 0, failures = 0, ignored = 0;
    for (host_test_t *test = s_first; test; test = test->next) {
        if (!selected(test, argc, argv)) {
            continue;
        }
        if (list) {
            printf("%s %s\n", test->name, test->tags);
            continue;
        }
        tests++;
        fflush(stdout);
        const pid_t pid = fork();
        if (pid == 0) {
            alarm(TEST_TIMEOUT_S);
            UnityBegin(test->file);
            UnityDefaultTestRun(test->fn, test->name, test->line);
            fflush(stdout);
            _exit(Unity.TestFailures ? EXIT_FAILED : Unity.TestIgnores ? EXIT_IGNORED : 0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) < 0) {
            perror("fork");
            return 2;
        }
        if (WIFSIGNALED(status)) {
            char what[64];
            snprintf(what, sizeof(what), "crashed with signal %d", WTERMSIG(status));
            report(test, WTERMSIG(status) == SIGALRM ? "did not finish: the firmware or the test hangs" : what);
            failures++;
        } else if (WEXITSTATUS(status) == EXIT_IGNORED) {
            ignored++;
        } else if (WEXITSTATUS(status) == EXIT_FAILED) {
            failures++;
        } else if (WEXITSTATUS(status) != 0) {
            report(test, "stopped by the mock, see above");
            failures++;
        }
    }
    if (list) {
        return 0;
    }
    printf("\n-----------------------\n%d Tests %d Failures %d Ignored\n%s\n", tests, failures, ignored,
           failures ? "FAIL" : "OK");
    return failures != 0;
}
