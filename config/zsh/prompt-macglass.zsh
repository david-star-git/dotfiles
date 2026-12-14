# prompt-macglass.zsh: the macglass prompt.
#
#   (ERROR)-(Exit Code 127)-(Command not found)     <- only after a failed command
#
#   ~/dotfiles main >      ("~" gray, directory blue, branch pink, arrow green)
#
# Uses terminal color names (2 = System Green, 1 = red, 8 = dim), so it follows
# kitty's palette. Sourced from ~/.zshrc. Replaces the old setprompt function.

autoload -Uz vcs_info add-zsh-hook
setopt prompt_subst

zstyle ':vcs_info:*' enable git
zstyle ':vcs_info:git:*' formats ' %F{5}%b%f'
zstyle ':vcs_info:git:*' actionformats ' %F{5}%b|%a%f'

_macglass_precmd() {
    local last=$?   # must be the first thing: the exit status of the last command
    vcs_info

    local err="" msg
    if (( last != 0 )); then
        case $last in
            1)   msg="General error" ;;
            2)   msg="Missing keyword, command, or permission problem" ;;
            126) msg="Permission denied / not executable" ;;
            127) msg="Command not found" ;;
            128) msg="Invalid argument to exit" ;;
            129) msg="Signal 1" ;;
            130) msg="Interrupted (Ctrl-C)" ;;
            137) msg="Killed (SIGKILL)" ;;
            *)   msg="Unknown error" ;;
        esac
        err="%F{8}(%F{1}ERROR%F{8})-(%F{1}Exit Code ${last}%F{8})-(%F{1}${msg}%F{8})%f"$'\n'
    fi

    # user@host only over SSH
    local who=""
    [[ -n $SSH_CLIENT ]] && who="%F{3}%n@%m%f "

    # green ">" normally, red for root or after a failure
    local arrow="%F{2}"
    (( EUID == 0 || last != 0 )) && arrow="%F{1}"

    # directory: "~" in gray, the rest in blue
    local d="${(%):-%3~}"
    d="${d//\%/%%}"
    local dir
    if [[ $d == \~* ]]; then
        dir="%F{8}~%F{4}${d#\~}%f"
    else
        dir="%F{4}${d}%f"
    fi

    PROMPT="${err}"$'\n'"${who}${dir}${vcs_info_msg_0_} ${arrow}>%f "
}

add-zsh-hook precmd _macglass_precmd

# background job count on the right, only when there are jobs
RPROMPT='%F{8}%(1j.%j job.)%f'
