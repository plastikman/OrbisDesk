#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""ACO: skip the break/continue merge when a merge predecessor block is empty.

try_merge_break_with_continue() in aco_lower_branches.cpp reads
pred.instructions.back() for every linear predecessor of the merge block.
lower_branches() walks the blocks in reverse and try_remove_simple_block()
can already have emptied a predecessor, so back() on an empty vector reads
the word before its storage and dereferences it (VF3 recomp through
vkd3d-proton 3.1, vkCreateComputePipelines: SIGSEGV at address 0x21).
An empty predecessor cannot be the exec-zero branch the merge needs, so the
merge is skipped and the shader compiles without that optimization.
The same code is unchanged in upstream Mesa main (2026-11).
"""
import pathlib
import sys

path = pathlib.Path(sys.argv[1]) / 'src/amd/compiler/aco_lower_branches.cpp'
text = path.read_text()
marker = 'OrbisDesk ACO empty merge predecessor v1'
if marker in text:
    print(path, 'already patched')
    raise SystemExit(0)
old = '''      Block& pred = ctx.program->blocks[merge_pred];
      Instruction* pred_branch = pred.instructions.back().get();'''
new = '''      Block& pred = ctx.program->blocks[merge_pred];
      /* OrbisDesk ACO empty merge predecessor v1: a block emptied by
       * try_remove_simple_block() has no branch to inspect. */
      if (pred.instructions.empty())
         return;
      Instruction* pred_branch = pred.instructions.back().get();'''
if text.count(old) != 1:
    raise SystemExit(f'{path}: expected exactly one try_merge_break_with_continue predecessor loop, found {text.count(old)}')
path.write_text(text.replace(old, new))
print(path, 'patched')
