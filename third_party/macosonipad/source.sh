# The cellular app of macOSOniPad (MIT), used unmodified. follow.sh moves REVISION.
REPOSITORY=https://github.com/Lessica/macOSOniPad.git
BRANCH=research/j418-cellular
REVISION=e4af7bccccfc50bcefee8deb218cae3ac3cf05b3
# What build.sh takes. Not rotation_control/patch_teamid.py: it breaks the signature, which only that project's kernel accepts.
USED=(source/shims/CellularControl source/rotation_control/ControlVisibilityFix.m source/tools/gen_control_l10n.py source/tools/icon_compat.py LICENSE)
# The iPad's side of the app's interface. Worth reading when it changes, not built.
RELATED=(source/shims/j418_basebandd.c source/shims/j418_sc.h source/shims/j418_sc.m)
