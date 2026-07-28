/* capreport_test.cxx — the startup capability report actually reports.
 *
 * The report's failure mode is silence, and silence is easy to ship: a
 * core::LogWriter registers itself with the logging subsystem when it
 * is constructed, and setLogParams() assigns levels by walking that
 * list once at startup — so a LogWriter created lazily inside a
 * function is never given a level and prints nothing. That is exactly
 * what happened to the original VA-API probe, which appeared to work
 * for months while emitting no output at all.
 *
 * This test captures stderr around rfb::logCapabilities() and asserts
 * that each expected section is present, so a regression to silence
 * fails the build rather than quietly removing diagnostics.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <core/LogWriter.h>
#include <core/Logger_stdio.h>

#include <rfb/CapabilityReport.h>

// Run f() with stderr redirected into a pipe and return what it wrote.
template <typename F>
static std::string captureStderr(F f)
{
  int pipefd[2];
  if (pipe(pipefd) != 0)
    return "";

  fflush(stderr);
  int saved = dup(STDERR_FILENO);
  dup2(pipefd[1], STDERR_FILENO);
  close(pipefd[1]);

  f();

  fflush(stderr);
  dup2(saved, STDERR_FILENO);
  close(saved);

  std::string out;
  char buf[4096];
  ssize_t n;
  // The report is far smaller than the pipe buffer, so a plain drain
  // without a reader thread is safe here.
  while ((n = read(pipefd[0], buf, sizeof(buf))) > 0)
    out.append(buf, n);
  close(pipefd[0]);

  return out;
}

static int failures = 0;

static void expectContains(const std::string& hay, const char* needle,
                           const char* what)
{
  if (hay.find(needle) == std::string::npos) {
    fprintf(stderr, "FAIL: %s — no '%s' in report\n", what, needle);
    failures++;
  }
}

int main(int, char**)
{
  core::initStdIOLoggers();
  core::LogWriter::setLogParams("*:stderr:100");

  std::string out = captureStderr([]{
    rfb::logCapabilities(rfb::capabilityServer);
  });

  if (out.empty()) {
    fprintf(stderr, "FAIL: capability report produced no output at all "
                    "(a LogWriter constructed after setLogParams() is "
                    "never assigned a level — keep them at file scope)\n");
    return 1;
  }

  expectContains(out, "acceleration capabilities", "header");
  expectContains(out, "active SIMD tier", "CPU/SIMD section");
  expectContains(out, "zlib", "compression section");
  expectContains(out, "end capabilities", "footer");

  // Every capability line must say what it is, and an unavailable one
  // must say why: a bare "no" is what this report exists to prevent.
  size_t pos = 0;
  int unavailable = 0, withReason = 0;
  while ((pos = out.find('\n', pos)) != std::string::npos) {
    size_t start = out.rfind('\n', pos - 1);
    std::string line = out.substr(start + 1, pos - start - 1);
    pos++;
    bool negative = line.find(" no ") != std::string::npos ||
                    line.find("unavailable") != std::string::npos ||
                    line.find("NOT usable") != std::string::npos ||
                    line.find(": none") != std::string::npos;
    if (!negative)
      continue;
    unavailable++;
    if (line.find('(') != std::string::npos ||
        line.find(" - ") != std::string::npos)
      withReason++;
  }

  if (unavailable > 0 && withReason < unavailable) {
    fprintf(stderr, "FAIL: %d of %d 'unavailable' lines carry no reason\n",
            unavailable - withReason, unavailable);
    failures++;
  }

  // Second call must be a no-op (the report is once per process).
  std::string again = captureStderr([]{
    rfb::logCapabilities(rfb::capabilityServer);
  });
  if (!again.empty()) {
    fprintf(stderr, "FAIL: report repeated on a second call\n");
    failures++;
  }

  if (failures) {
    printf("%d FAILURES\n", failures);
    return 1;
  }

  printf("capability report OK (%zu bytes, %d unavailable lines all with "
         "reasons)\n", out.size(), unavailable);
  printf("ALL PASS\n");
  return 0;
}
