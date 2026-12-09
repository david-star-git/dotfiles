# prompt-macglass.zsh : two-line-free prompt in the macglass palette.
# Uses terminal color names (2 = System Green, 8 = dim), so it follows kitty's
# palette automatically. Source it from ~/.zshrc:
#   source ~/.config/zsh/prompt-macglass.zsh

autoload -Uz vcs_info add-zsh-hook
setopt prompt_subst

zstyle ':vcs_info:*' enable git
zstyle ':vcs_info:git:*' formats ' %F{8}%b%f'
zstyle ':vcs_info:git:*' actionformats ' %F{8}%b|%a%f'

add-zsh-hook precmd vcs_info

# directory (last 3 parts), git branch, then a green ">" (red after a failure)
PROMPT='%F{7}%3~%f${vcs_info_msg_0_} %(?.%F{2}.%F{1})>%f '
RPROMPT='%F{8}%(1j.%j job.)%f'
