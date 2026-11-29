#ifndef FOREVERTAS_TESTS_TEST_TABS_H
#define FOREVERTAS_TESTS_TEST_TABS_H

// The window's tabs for a test (docs/TABS.md): a results folder of the
// test's own (where the tabs and TASes are saved) and the tabs reopened
// from it; the test drives the shown tab's search and viewer.
#include "app/tab_manager.h"
#include "app/tas_library.h"

#include <QTemporaryDir>

#include <memory>

namespace forevertas::tests {

class TestTabs {
public:
    // root: the results folder (empty: a temporary one).
    explicit TestTabs(const QString &root = {}) {
        if (root.isEmpty()) {
            temporary_ = std::make_unique<QTemporaryDir>();
            qputenv("FOREVERTAS_AUTORESTARTS_ROOT", temporary_->path().toUtf8());
        } else {
            qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.toUtf8());
        }
        tabs_ = std::make_unique<app::TabManager>(library_);
        tabs_->restore();
    }
    ~TestTabs() {
        tabs_->requestShutdown();
        tabs_.reset();
    }
    app::TabManager &tabs() { return *tabs_; }
    app::SearchController &controller() { return *tabs_->current()->controller(); }
    viewer::RaceViewerController &viewer() { return *tabs_->current()->viewer(); }
    QObject *object() { return tabs_.get(); }

private:
    std::unique_ptr<QTemporaryDir> temporary_;
    app::TasLibrary library_;
    std::unique_ptr<app::TabManager> tabs_;
};

}  // namespace forevertas::tests

#endif
