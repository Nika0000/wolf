#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

using Catch::Matchers::Contains;
using Catch::Matchers::Equals;

#include <exceptions/exceptions.h>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

TEST_CASE("Exceptions", "[Exceptions]") {
  safe_dump_stacktrace_to("stacktrace.txt");
  auto stacktrace = load_stacktrace_from("stacktrace.txt")->resolve();

  REQUIRE(stacktrace.frames.size() > 0);
  stacktrace.print(std::cout, false);

  // TODO: seems to be different when running on Github Actions
  //  REQUIRE_THAT(stacktrace.frames[0].filename, EndsWith("src/moonlight-server/exceptions/exceptions.h"));
  //  REQUIRE_THAT(stacktrace.frames[0].symbol, Equals("safe_dump_stacktrace_to"));
}

TEST_CASE("A crash ends the process even when its clean up hangs", "[Exceptions]") {
  const auto child = fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    std::atexit([] { pause(); });
    alarm(5); // ends the child if the handler hangs
    shutdown_handler(SIGQUIT);
  }

  int status = 0;
  REQUIRE(waitpid(child, &status, 0) == child);
  REQUIRE(WIFEXITED(status));
  REQUIRE(WEXITSTATUS(status) == SIGQUIT);
}
