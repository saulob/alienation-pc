# Switched copies for the counter-proofs of several games on one profile, written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P shared_profile_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(src/runtime_savedata.c)
switched(save-not-held
    "    return file_lock_take(path,LOCK_WAIT_MS,held);"
    "    if (mutant_on(\"save-not-held\")) { *held=NO_FILE_LOCK; return FILE_LOCK_HELD; }\n    return file_lock_take(path,LOCK_WAIT_MS,held);")
switched(first-save-not-held
    "if (mode & (MODE_CREATE|MODE_CREATE2)) make_dirs(base);"
    "if ((mode & (MODE_CREATE|MODE_CREATE2)) && !mutant_on(\"first-save-not-held\")) make_dirs(base);")
switched(read-lets-go
    "    slots[slot].save_lock=held;"
    "    if (!writable && !view && mutant_on(\"read-lets-go\")) file_lock_release(&held);\n    slots[slot].save_lock=held;")
switched(view-lets-go
    "    slots[slot].view=view;"
    "    slots[slot].view=view;\n    if (mutant_on(\"view-lets-go\") && view) file_lock_release(&held);")
switched(deleted-while-used
    "if (is_dir(base) && lock_save(host,&held)!=FILE_LOCK_HELD) failed=ERR_INTERNAL;"
    "if (!mutant_on(\"deleted-while-used\") && is_dir(base) && lock_save(host,&held)!=FILE_LOCK_HELD) failed=ERR_INTERNAL;")
switched(let-go-before-the-marks
    "        held=slots[slot].save_lock;"
    "        held=slots[slot].save_lock;\n        if (mutant_on(\"let-go-before-the-marks\")) file_lock_release(&held);")
switched(written-without-a-lock
    "    if (!alone && (writable || (mode"
    "    if (!alone && !mutant_on(\"written-without-a-lock\") && (writable || (mode")
switched(link-not-followed
    "static void follow_link(char *host, size_t size) {\n"
    "static void follow_link(char *host, size_t size) {\n    if (mutant_on(\"link-not-followed\")) return;\n")
switched(waiting-save-not-told
    "if (writable && committed>=0 && committed_listener)"
    "if (writable && (committed==0 || (committed>0 && !mutant_on(\"waiting-save-not-told\"))) && committed_listener)")
switched(end-does-not-wait
    "while (__atomic_load_n(&saving,__ATOMIC_ACQUIRE) &&"
    "while (!mutant_on(\"end-does-not-wait\") && __atomic_load_n(&saving,__ATOMIC_ACQUIRE) &&")
switched(other-writer-lost
    "!=slots[slot].content && keep_other_save(slots[slot].host)) {"
    "!=slots[slot].content && !mutant_on(\"other-writer-lost\") && keep_other_save(slots[slot].host) && !mutant_on(\"other-writer-written-over\")) {")
# Steps of the kept copy that the test makes fail, and the mistake they show.
switched(step-copy
    "        if (copy_tree(host,temp) || sync_tree(temp,&unused)) {"
    "        if (mutant_on(\"step-copy\") || copy_tree(host,temp) || sync_tree(temp,&unused)) {")
switched(step-replace
    "        if (rename(temp,kept)) {"
    "        if (mutant_on(\"step-replace\") || rename(temp,kept)) {")
switched(step-remove
    "        if (replaced) remove_tree(earlier);"
    "        if (replaced && !mutant_on(\"step-remove\")) remove_tree(earlier);")
switched(kept-copy-removed-first
    "        if (replaced && rename(kept,earlier)) {"
    "        if (replaced && mutant_on(\"kept-copy-removed-first\")) remove_tree(kept);\n        else if (replaced && rename(kept,earlier)) {")
write_switched_c(${OUTPUT_DIR}/runtime_savedata.c)

switched_source(src/unx/unx_integrity.cpp)
switched(record-not-held
    "const int taken = file_lock_take("
    "const int taken = ::MutantOn(\"record-not-held\") ? int(FILE_LOCK_HELD) : file_lock_take(")
switched(stale-record-written
    "if (take_in) store.take_in();"
    "if (take_in && !::MutantOn(\"stale-record-written\") && !(store.waiting_ && ::MutantOn(\"nothing-read-without-a-turn\"))) store.take_in();")
switched(record-written-without-a-lock
    "store.waiting_ = taken != FILE_LOCK_HELD;"
    "store.waiting_ = taken == FILE_LOCK_BUSY || (taken != FILE_LOCK_HELD && !::MutantOn(\"record-written-without-a-lock\"));")
switched(pending-mark-not-written
    "        if (!unkept_.empty()) keep_aside();"
    "        if (!unkept_.empty() && !::MutantOn(\"pending-mark-not-written\")) keep_aside();")
switched(pending-mark-removed-unwritten
    "        return;\n    }\n    unkept_.clear();"
    "        if (!::MutantOn(\"pending-mark-removed-unwritten\")) return;\n    }\n    unkept_.clear();")
switched(damaged-pending-mark-removed
    "|| !json->operator[](\"marks\").is_object()) continue;"
    "|| !json->operator[](\"marks\").is_object()) {\n            if (::MutantOn(\"damaged-pending-mark-removed\")) aside_.push_back(it->path());\n            continue;\n        }")
switched(no-last-try
    "    if (!lock || (!unsaved_ && unkept_.empty())) return;"
    "    if (!lock || (!unsaved_ && unkept_.empty()) || ::MutantOn(\"no-last-try\")) return;")
switched(recovery-not-taken-in
    "if (recovered_.insert(id).second && !causes_"
    "if (recovered_.insert(id).second && !::MutantOn(\"recovery-not-taken-in\") && !causes_")
switched(old-record-wins
    "const bool from_before = recovered_"
    "const bool from_before = !::MutantOn(\"old-record-wins\") && recovered_")
switched(newer-record-written-over
    "    writable_ = disk.writable_;"
    "    writable_ = disk.writable_ || ::MutantOn(\"newer-record-written-over\");")
switched(damaged-history-written-over
    "if (history_state_ == History::Damaged) {"
    "if (history_state_ == History::Damaged && !::MutantOn(\"damaged-history-written-over\")) {")
switched(newer-history-written-over
    "if (waiting_ || history_state_ == History::Newer) return false;"
    "if (waiting_ || (history_state_ == History::Newer && !::MutantOn(\"newer-history-written-over\"))) return false;")
switched(written-without-a-turn
    "    if (waiting_) return;\n    if (!writable_)"
    "    if (waiting_ && !::MutantOn(\"written-without-a-turn\")) return;\n    if (!writable_)")
write_switched(${OUTPUT_DIR}/unx_integrity.cpp)

switched_source(src/unx/whole_file.h)
switched(old-copies-removed-first
    "    bool whole = !ec && StepWorks("
    "    if (copies.size() >= kKeptCopies && ::MutantOn(\"old-copies-removed-first\")) std::filesystem::remove_all(copies[1].second);\n    bool whole = !ec && StepWorks(")
switched(failed-write-ignored
    "if (!out || !StepWorks(\"close\", temp)) return"
    "if ((!out || !StepWorks(\"close\", temp)) && !::MutantOn(\"failed-write-ignored\")) return")
switched(failed-flush-ignored
    "if (durable && !FlushToDisk(temp)) return"
    "if (durable && !FlushToDisk(temp) && !::MutantOn(\"failed-flush-ignored\")) return")
switched(failed-replace-ignored
    "        std::filesystem::remove(temp, ec);\n        return false;"
    "        std::filesystem::remove(temp, ec);\n        return ::MutantOn(\"failed-replace-ignored\");")
write_switched(${OUTPUT_DIR}/unx/whole_file.h)
