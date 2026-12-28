// kama.testrun.h — `kama test`'s runner (KR-747): it starts the built test program, once for each test or for the tests that
// share a fixture's value, several at a time, and says how each test ended. What the program does on its side is
// include/kama_test.h.
#pragma once
#include <functional>
#include <string>
#include <vector>

// One `@test` function, as the emitter found it. Its place in the list is the number the program knows it by.
struct TestCase {
    std::string name;            // `module::function`, or the bare name in a file with no module
    std::string file;
    int         line = 0;
    std::string skip, panics;    // the attribute's texts, empty where it has none
    bool        alone = false;
    int         timeout = 0;     // seconds, 0 where the attribute names none
    std::string fixture;         // the `@testFixture` that makes its value, by name, empty where it names none
    int         shares = -1;     // the tests with the same number here share one value, so they run in one process
    std::string unless;          // the function that says why it cannot run here
};

enum class TestEnd { Passed, Failed, Skipped };
struct TestResult {
    TestEnd     end = TestEnd::Failed;
    std::string why;             // a failure's or a skip's reason, one line
    std::string output;          // what a test that did not pass printed: its last 256 KB
    std::string panic;           // the line of it that a panic ended the test with
    double      seconds = 0;
};

struct TestRun {
    std::string              program;    // absolute: a test runs in another directory
    std::vector<std::string> words;      // the program's own arguments, after `--`
    std::string              dir;        // the directory the tests run in, "" for this one
    std::string              scratch;    // absolute, and there already: a process's output goes to a file in it
    int                      jobs = 1;
    int                      timeout = 60;
    bool                     noSkip = false;     // a test its `unless:` skips is a failure
    bool                     progress = false;   // say how many have ended, on stderr
};

// Runs the tests `chosen` names, and hands each result to `done` in that order, whatever order they end in. Returns 0, or
// the signal that stopped the run, with every process it had started ended, or -1 when no test could be run at all.
int runTests(const std::vector<TestCase>& tests, const std::vector<size_t>& chosen, const TestRun& run,
             const std::function<void(size_t, const TestResult&)>& done);
