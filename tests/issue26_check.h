// Checks and counter-proofs of the issue #26 suites, printed as the lines tools/test.ps1 counts.
#pragma once

#include <atomic>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
#include <vector>

inline int g_checks = 0;
inline int g_failures = 0;
inline std::vector<std::string> g_inputs;

// What is under test, printed with every failure inside its scope.
struct CheckedInput {
    explicit CheckedInput(std::string text) {
        g_inputs.push_back(std::move(text));
    }
    ~CheckedInput() {
        g_inputs.pop_back();
    }
    CheckedInput(const CheckedInput&) = delete;
    CheckedInput& operator=(const CheckedInput&) = delete;
};

inline void ReportFailure(const char* file, int line, const char* expected, const std::string& observed) {
    ++g_failures;
    std::printf("FAIL %s:%d: %s\n", file, line, expected);
    std::string inputs;
    for (const std::string& input : g_inputs) {
        inputs += (inputs.empty() ? "" : " | ") + input;
    }
    if (!inputs.empty()) {
        std::printf("  input: %s\n", inputs.c_str());
    }
    if (!observed.empty()) {
        std::printf("  observed: %s\n", observed.c_str());
    }
}

#define CHECK_SEEN(condition, observed)                                                                        \
    do {                                                                                                       \
        ++g_checks;                                                                                            \
        if (!(condition)) {                                                                                    \
            ReportFailure(__FILE__, __LINE__, #condition, observed);                                           \
        }                                                                                                      \
    } while (0)
#define CHECK(condition) CHECK_SEEN(condition, std::string{})

// A property check returns what it saw when the property does not hold, and nothing when it does.
template <typename Check>
std::string CheckProperty(const char* property, Check&& check) {
    std::string seen;
    try {
        seen = check();
    } catch (const std::exception& error) {
        seen = std::string{"the check broke: "} + error.what();
    }
    ++g_checks;
    if (!seen.empty()) {
        ++g_failures;
        std::printf("FAIL %s: %s\n", property, seen.c_str());
    }
    return seen;
}

inline std::atomic<unsigned> g_mutation_reached{0};

// Part of the changed text of every copy (issue26_mutants.cmake): tells that the change ran.
inline bool MutationReached() {
    ++g_mutation_reached;
    return true;
}

struct CounterProof {
    const char* mutant;
    const char* property;
    const char* symptom; ///< part of what the check has to see
};

// The same check on a changed copy of the source. `baseline` is what it saw on the source itself.
template <typename Check>
void CheckMutant(const CounterProof& proof, const std::string& baseline, Check&& check) {
    std::string seen;
    const char* outcome = "INFRASTRUCTURE ERROR";
    if (!baseline.empty()) {
        outcome = "BASELINE FAILED";
        seen = "not run, the unchanged source has: " + baseline;
    } else {
        g_mutation_reached = 0;
        try {
            seen = check();
            if (g_mutation_reached == 0) {
                outcome = "NOT EXERCISED";
            } else if (seen.empty()) {
                outcome = "SURVIVED";
            } else if (seen.find(proof.symptom) != std::string::npos) {
                outcome = "DETECTED";
            }
        } catch (const std::exception& error) {
            seen = std::string{"the check broke: "} + error.what();
        }
    }
    ++g_checks;
    std::printf("MUTATION %s %s | property: %s | expected: %s | observed: %s\n", outcome, proof.mutant, proof.property,
                proof.symptom, seen.empty() ? "the property holds" : seen.c_str());
    if (std::string{outcome} != "DETECTED") {
        ++g_failures;
        std::printf("FAIL counter-proof %s: %s\n", proof.mutant, outcome);
    }
}
