# Bash completion for kpm.
#
# Install via `make install` (bash-completion auto-loads files from
# ~/.local/share/bash-completion/completions or the system equivalent), or
# source this file from the current shell.

_kpm_completion()
{
    local cur prev
    local commands="init add setup sync plan build clean run test-matrix tree doctor list explain info help version"
    local kpm_bin="${KPM_COMPLETION_BIN:-kpm}"
    local i word cmd dir targets target prefix
    local -a target_args

    COMPREPLY=()
    if (( COMP_CWORD == 0 )); then
        return 0
    fi
    cur=${COMP_WORDS[COMP_CWORD]}
    prev=${COMP_WORDS[COMP_CWORD - 1]}

    # Value of the global -C option: complete directories.
    if [[ $prev == "-C" ]]; then
        COMPREPLY=( $(compgen -d -- "$cur") )
        compopt -o filenames 2>/dev/null
        return 0
    fi

    # Find the completed command, retaining a global -C value for target
    # lookup in another workspace.
    cmd=""
    dir=""
    i=1
    while (( i < COMP_CWORD )); do
        word=${COMP_WORDS[i]}
        case "$word" in
            -C)
                if (( i + 1 < COMP_CWORD )); then
                    dir=${COMP_WORDS[i + 1]}
                    (( i += 2 ))
                else
                    (( i += 1 ))
                fi
                ;;
            --help|-h|--version|-V)
                return 0
                ;;
            -*)
                (( i += 1 ))
                ;;
            *)
                cmd=$word
                break
                ;;
        esac
    done

    if [[ -z $cmd ]]; then
        if [[ $cur == -* ]]; then
            COMPREPLY=( $(compgen -W "-C -h --help -V --version" -- "$cur") )
        else
            COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
        fi
        return 0
    fi

    target_args=()
    if [[ -n $dir ]]; then
        target_args=(-C "$dir")
    fi

    case "$cmd" in
        plan|build|clean|run)
            if [[ $prev == "--target" ]]; then
                targets=$("$kpm_bin" "${target_args[@]}" __targets 2>/dev/null)
                COMPREPLY=( $(compgen -W "$targets" -- "$cur") )
            elif [[ $cur == --target=* ]]; then
                prefix=${cur#--target=}
                targets=$("$kpm_bin" "${target_args[@]}" __targets 2>/dev/null)
                for target in $targets; do
                    if [[ $target == "$prefix"* ]]; then
                        COMPREPLY+=("--target=$target")
                    fi
                done
            elif [[ -z $cur || $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--target" -- "$cur") )
            fi
            ;;
        add)
            if [[ -z $cur || $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--version --source --no-deps" -- "$cur") )
            fi
            ;;
        list|explain|info)
            if [[ -z $cur || $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--all" -- "$cur") )
            fi
            ;;
        sync)
            if [[ -z $cur || $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--update --allow-dirty" -- "$cur") )
            fi
            ;;
        setup)
            if [[ -z $cur || $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--cache --toolchains --toolchain-source --qemu --write-env --no-write-env --shell-rc --yes" -- "$cur") )
            fi
            ;;
        help)
            COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
            ;;
    esac
    return 0
}

complete -F _kpm_completion kpm
