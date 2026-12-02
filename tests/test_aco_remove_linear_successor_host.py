#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host reproduction of the ACO remove_linear_successor() edge corruption.

Compiles Mesa 26.0.8's remove_linear_successor() body twice, as shipped and
with the replacement from tools/vk-h0/patch-mesa-aco-remove-succ.py, against
a minimal Block whose edge vectors keep ACO small_vec semantics (uint16_t
length, pop_back without a bounds check). A block with three linear
successors becomes unreachable:

- upstream: the stale range-for entry underflows an empty predecessor list
  and leaves the block as a predecessor of a reachable successor;
- patched: every edge is removed exactly once.
"""
from pathlib import Path
import ast
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / "tools/vk-h0/patch-mesa-aco-remove-succ.py"

# Mesa 26.0.8 src/amd/compiler/aco_lower_branches.cpp, unchanged except that
# ASSERTED/assert lines are kept as in a release (NDEBUG) build.
UPSTREAM = '''
void
remove_linear_successor(branch_ctx& ctx, Block& block, uint32_t succ_index)
{
   Block& succ = ctx.program->blocks[succ_index];
   ASSERTED auto it = std::remove(succ.linear_preds.begin(), succ.linear_preds.end(), block.index);
   assert(std::next(it) == succ.linear_preds.end());
   succ.linear_preds.pop_back();
   it = std::remove(block.linear_succs.begin(), block.linear_succs.end(), succ_index);
   assert(std::next(it) == block.linear_succs.end());
   block.linear_succs.pop_back();

   if (succ.linear_preds.empty()) {
      /* This block became unreachable - Recursively remove successors. */
      succ.instructions.clear();
      for (unsigned i : succ.linear_succs)
         remove_linear_successor(ctx, succ, i);
   }
}
'''

HARNESS = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <vector>
#define ASSERTED

/* ACO small_vec semantics that matter here: inline storage, uint16_t length,
 * pop_back() only asserts (compiled out in release). */
template <typename T, uint32_t Size> struct small_vec {
   T storage[64] = {};
   uint16_t length = 0;
   T* begin() { return storage; }
   T* end() { return storage + length; }
   const T* begin() const { return storage; }
   const T* end() const { return storage + length; }
   bool empty() const { return length == 0; }
   void push_back(T v) { storage[length++] = v; }
   void pop_back() { --length; }
};

struct Block {
   using edge_vec = small_vec<uint32_t, 2>;
   uint32_t index;
   edge_vec linear_preds, linear_succs;
   std::vector<int> instructions;
};
struct Program { std::vector<Block> blocks; };
struct branch_ctx { Program* program; };

BODY

static bool has(const Block::edge_vec& v, uint32_t x)
{
   return std::find(v.begin(), v.end(), x) != v.end();
}

int main()
{
   Program p;
   p.blocks.resize(7);
   for (uint32_t i = 0; i < 7; i++)
      p.blocks[i].index = i;
   auto edge = [&](uint32_t a, uint32_t b) {
      p.blocks[a].linear_succs.push_back(b);
      p.blocks[b].linear_preds.push_back(a);
   };
   edge(0, 1);
   edge(1, 2); edge(1, 3); edge(1, 4); /* 4: discard early-exit, third successor */
   edge(5, 2); edge(6, 3);             /* 2 and 3 stay reachable */
   p.blocks[1].instructions = {1, 2};
   branch_ctx ctx{&p};

   remove_linear_successor(ctx, p.blocks[0], 1);

   const Block& b1 = p.blocks[1];
   int bad = 0;
   if (!b1.instructions.empty()) { puts("block 1 not cleared"); bad++; }
   if (b1.linear_succs.length != 0) { printf("block 1 succs length %u\n", b1.linear_succs.length); bad++; }
   for (uint32_t s : {2u, 3u, 4u}) {
      if (p.blocks[s].linear_preds.length > 8) {
         printf("block %u preds length underflow %u\n", s, p.blocks[s].linear_preds.length);
         bad++;
      } else if (has(p.blocks[s].linear_preds, 1)) {
         printf("block %u still lists unreachable block 1 as predecessor\n", s);
         bad++;
      }
   }
   if (!has(p.blocks[2].linear_preds, 5) || !has(p.blocks[3].linear_preds, 6)) {
      puts("unrelated predecessor removed");
      bad++;
   }
   printf("%s\n", bad ? "CORRUPT" : "CONSISTENT");
   return bad ? 1 : 0;
}
'''


def patch_strings():
    tree = ast.parse(PATCH.read_text())
    values = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            if node.targets[0].id in ("old", "new") and isinstance(node.value, ast.Constant):
                values[node.targets[0].id] = node.value.value
    assert set(values) == {"old", "new"}, "patch script old/new strings not found"
    return values["old"], values["new"]


def run(body, tmp, name):
    source = Path(tmp) / f"{name}.cpp"
    binary = Path(tmp) / name
    source.write_text(HARNESS.replace("BODY", body))
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    subprocess.run([*cxx, "-std=c++17", "-O1", "-DNDEBUG", "-o", str(binary), str(source)], check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    return result.returncode, result.stdout


def main():
    old, new = patch_strings()
    assert UPSTREAM.count(old) == 1, "patch does not match the Mesa 26.0.8 body"
    patched = UPSTREAM.replace(old, new)
    with tempfile.TemporaryDirectory() as tmp:
        rc, out = run(UPSTREAM, tmp, "upstream")
        print("upstream:", out.strip().replace("\n", "; "))
        assert rc != 0 and "CORRUPT" in out, "upstream body no longer reproduces the corruption"
        rc, out = run(patched, tmp, "patched")
        print("patched:", out.strip().replace("\n", "; "))
        assert rc == 0 and "CONSISTENT" in out, "patched body leaves an inconsistent CFG"
    print("ok")


if __name__ == "__main__":
    main()
