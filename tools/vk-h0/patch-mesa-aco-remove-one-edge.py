#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""ACO: remove_linear_successor() removes exactly one edge.

remove_linear_successor() in aco_lower_branches.cpp drops the edge
block -> succ with std::remove + pop_back on both edge vectors. std::remove
moves every occurrence of the value to the tail, but pop_back drops only one
element, and when the value is absent pop_back still drops the last valid
entry (or underflows the uint16_t length of an empty small_vec to 65535).

A block can hold the same successor twice: try_remove_simple_block()
redirects a predecessor's jump to the removed block's successor without
looking at the third (discard early-exit) entry, so a predecessor ending
in {fallthrough, X, X} with X listing it twice is reachable. Removing that
edge then leaves one stale copy in each vector, and the next removal of
the second copy finds nothing and pops an unrelated entry. Once a length
underflows, the next std::remove walks the heap: GTA IV 1.0.8.0 through
DXVK still crashed in remove_linear_successor (vkCreateGraphicsPipelines,
SIGSEGV reading at a page boundary) with the copy fix from
patch-mesa-aco-remove-succ.py in place (OrbisDesk 05.07, run-0086).

Erasing the first occurrence keeps the edge multiset consistent (one call
per edge, order kept as small_vec::erase shifts the tail) and does nothing
for an edge that is already gone. The code is unchanged in upstream
Mesa 26.0.8. Applied after patch-mesa-aco-remove-succ.py.
"""
import pathlib
import sys

path = pathlib.Path(sys.argv[1]) / 'src/amd/compiler/aco_lower_branches.cpp'
text = path.read_text()
marker = 'OrbisDesk ACO remove one edge v1'
if marker in text:
    print(path, 'already patched')
    raise SystemExit(0)
old = '''   Block& succ = ctx.program->blocks[succ_index];
   ASSERTED auto it = std::remove(succ.linear_preds.begin(), succ.linear_preds.end(), block.index);
   assert(std::next(it) == succ.linear_preds.end());
   succ.linear_preds.pop_back();
   it = std::remove(block.linear_succs.begin(), block.linear_succs.end(), succ_index);
   assert(std::next(it) == block.linear_succs.end());
   block.linear_succs.pop_back();
'''
new = '''   Block& succ = ctx.program->blocks[succ_index];
   /* OrbisDesk ACO remove one edge v1: a block can list the same successor
    * twice; std::remove + pop_back would leave stale copies or pop an
    * unrelated entry. Erase exactly one occurrence of the edge. */
   auto pred_it = std::find(succ.linear_preds.begin(), succ.linear_preds.end(), block.index);
   if (pred_it != succ.linear_preds.end())
      succ.linear_preds.erase(pred_it);
   auto succ_it = std::find(block.linear_succs.begin(), block.linear_succs.end(), succ_index);
   if (succ_it != block.linear_succs.end())
      block.linear_succs.erase(succ_it);
'''
if text.count(old) != 1:
    raise SystemExit(f'{path}: expected exactly one edge removal block, found {text.count(old)}')
path.write_text(text.replace(old, new))
print(path, 'patched')
