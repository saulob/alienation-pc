test_path_is_absolute() {
    case "${1%/}/" in
        /|*//*|*/./*|*/../*|*/.git/*|*/.claude/*) return 1 ;;
        /*) return 0 ;;
        *) return 1 ;;
    esac
}

new_test_temp_directory() {
    local checkout parent requested=${TMPDIR-/tmp} prefix=$2
    checkout=$(realpath -e -- "$1") || return 1
    test_path_is_absolute "$requested" && [[ $prefix =~ ^[a-z0-9-]+$ ]] || return 1
    parent=$(realpath -e -- "$requested") || return 1
    [[ $parent == "${requested%/}" && $parent/ != "$checkout/"* ]] || return 1
    mktemp -d -- "$parent/$prefix.XXXXXXXX"
}

refuse_cleanup() { # rule path
    echo "cleanup refused, $1: $2" >&2
    return 1
}

remove_owned_test_tree() {
    local checkout directory=$2 target=${3-$2} unsafe
    checkout=$(realpath -e -- "$1") || { refuse_cleanup 'no checkout' "$1"; return 1; }
    test_path_is_absolute "$directory" && test_path_is_absolute "$target" ||
        { refuse_cleanup 'not a plain absolute path' "$target"; return 1; }
    [[ $(realpath -e -- "$directory") == "$directory" && $directory/ != "$checkout/"* &&
       $checkout/ != "$directory/"* && $target/ == "$directory/"* ]] ||
        { refuse_cleanup "outside the test's own folder $directory" "$target"; return 1; }
    if [[ ! -e $target && ! -L $target ]]; then return 0; fi
    [[ $(realpath -e -- "$target") == "$target" ]] || { refuse_cleanup 'reached through a link' "$target"; return 1; }
    unsafe=$(find -P "$target" -xdev \( -type l -o -iname .git -o -iname .claude \) -print -quit) ||
        { refuse_cleanup 'its contents cannot be listed' "$target"; return 1; }
    [[ -z $unsafe ]] || { refuse_cleanup 'it holds a link, .git or .claude' "$unsafe"; return 1; }
    rm -rf --one-file-system -- "$target" || { refuse_cleanup 'the removal failed' "$target"; return 1; }
}
