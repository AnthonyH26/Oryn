// The projects in examples/ are there to be copied from, so they have to work: their own tests are run.
#include "check.h"
#include "check/GameTest.h"
#include "project/Project.h"
#include "script/Scripting.h"

#include <iostream>
#include <string>

void testExamples() {
    scripting::install();
    for (const char* file : {"Gem Hunt/Gem Hunt.oryn", "Graph Gem/Graph Gem.oryn"}) {
        const Project project = loadProject(std::string(TEST_DATA_DIR) + "/../../examples/" + file);
        project.use();
        const auto tests = gametest::find(project);
        CHECK(!tests.empty());
        for (const gametest::Result& r : gametest::run(project, tests)) {
            if (!r.problem.empty()) std::cout << file << ", " << r.file << ": " << r.problem << std::endl;
            CHECK(r.problem.empty());
        }
    }
    Project{}.use();
}
