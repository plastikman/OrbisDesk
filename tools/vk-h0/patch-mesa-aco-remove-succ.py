#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""ACO: iterate over a copy of the successors when removing an unreachable block.

remove_linear_successor() in aco_lower_branches.cpp, once a successor loses
its last linear predecessor, recurses with a range-for over
succ.linear_succs, but every recursive call erases its own entry from that
same vector (std::remove + pop_back). The range-for keeps the old end
iterator, so with three successors (a block that also branches to the
discard early-exit block, added in aco_lower_to_hw_instr.cpp) the third
iteration reads a stale entry and removes an edge that no longer exists:

- the stale successor no longer lists the block as a predecessor, so
  std::remove finds nothing and pop_back drops an unrelated predecessor, or
  underflows the uint16_t length of an empty small_vec to 65535;
- the still-valid successor is popped from the block without removing the
  block from that successor's predecessors, leaving an empty, unreachable
  block as a predecessor (the state try_merge_break_with_continue later
  dereferenced, see patch-mesa-aco-empty-pred.py).

With the length underflowed, the next std::remove walks ~256 KiB of heap and
faults on a write at a page boundary (GTA IV 1.0.8.0 through DXVK,
vkCreateGraphicsPipelines, SIGSEGV in remove_linear_successor). Iterating
over a copy removes each successor exactly once; the CFG result is what
the loop intended. The same code is unchanged in upstream Mesa 26.0.8.
"""
import pathlib
import sys

path = pathlib.Path(sys.argv[1]) / 'src/amd/compiler/aco_lower_branches.cpp'
text = path.read_text()
marker = 'OrbisDesk ACO remove linear successor copy v1'
if marker in text:
    print(path, 'already patched')
    raise SystemExit(0)
old = '''      succ.instructions.clear();
      for (unsigned i : succ.linear_succs)
         remove_linear_successor(ctx, succ, i);'''
new = '''      succ.instructions.clear();
      /* OrbisDesk ACO remove linear successor copy v1: each recursive call
       * erases its entry from succ.linear_succs, so iterate over a copy. */
      const Block::edge_vec succs = succ.linear_succs;
      for (unsigned i : succs)
         remove_linear_successor(ctx, succ, i);'''
if text.count(old) != 1:
    raise SystemExit(f'{path}: expected exactly one recursive successor loop, found {text.count(old)}')
path.write_text(text.replace(old, new))
print(path, 'patched')
