#import <Foundation/Foundation.h>

#include <clocale>
#include <cstring>

#import "lens.h"

int main(int argc, char** argv) {
  @autoreleasepool {
    std::setlocale(LC_CTYPE, "UTF-8");
    if (argc > 1 && !strcmp(argv[1], "--lens-selftest")) return hfview::lensSelfTest(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--lens-probe")) return hfview::lensProbe();
    if (argc > 1 && (!strcmp(argv[1], "--viewer") || argv[1][0] != '-')) return hfview::runViewer(argc, argv);
    return hfview::runLens();
  }
}
