#ifndef BRANCH_PERFECT_H
#define BRANCH_PERFECT_H

#include "address.h"
#include "modules.h"

// Ideal direction predictor used as an upper-bound configuration.  The
// decoupled frontend supplies the dynamic direction oracle explicitly; this
// module keeps ChampSim's ordinary branch-predictor interface free of a trace
// dependency while selecting the ideal configuration in the generated core.
struct perfect : champsim::modules::branch_predictor {
  using branch_predictor::branch_predictor;

  bool predict_branch(champsim::address) { return true; }
  void last_branch_result(champsim::address, champsim::address, bool, uint8_t) {}
};

#endif
