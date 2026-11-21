#pragma once

#include <cstddef>
#include <functional>
#include <string>

#include "dlc_view.h"
#include "trg/launcher.h"
#include "trg/platform.h"

namespace aln {

class DlcPage {
public:
    struct Actions {
        std::function<void()> install_single;
        std::function<void()> install_folder;
        std::function<void(const std::string& label)> remove_single;
        std::function<void()> remove_all;
    };

    void Refresh(GameFileState files, const GameBuild* build, const GameRoots& roots);
    void ClearFeedback();
    void SetFeedback(DlcFeedback feedback);
    void Draw(trg::Ui& ui, trg::Task& install_task, const std::string& active_item, bool pinned, const Actions& actions);

    const DlcPageView& view() const { return view_; }

private:
    enum class ConfirmKind { kNone, kSingle, kAll };

    void DrawConfirmModal(trg::Ui& ui, const Actions& actions);

    DlcPageView view_;
    DlcFeedback feedback_;
    ConfirmKind confirm_kind_ = ConfirmKind::kNone;
    bool open_confirm_ = false;
    std::string confirm_label_;
    std::string confirm_name_;
    size_t confirm_count_ = 0;
};

} // namespace aln
