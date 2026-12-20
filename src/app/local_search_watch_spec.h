#ifndef FOREVERTAS_APP_LOCAL_SEARCH_WATCH_SPEC_H
#define FOREVERTAS_APP_LOCAL_SEARCH_WATCH_SPEC_H

#include "conditions/condition_program.h"
#include <QtGlobal>
#include <optional>

namespace forevertas::app {
struct LocalSearchWatchSpec {
    double improvementKph = 0;
    quint64 attempts = 0;
    std::optional<ConditionProgram> baseCondition;
};

}  // namespace forevertas::app
#endif
