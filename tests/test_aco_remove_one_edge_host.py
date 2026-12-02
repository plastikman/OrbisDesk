#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host check of tools/vk-h0/patch-mesa-aco-remove-one-edge.py.

Compiles Mesa 26.0.8's remove_linear_successor() with the copy fix
(patch-mesa-aco-remove-succ.py), with and without the one-edge fix, against
a minimal Block whose edge vectors keep ACO small_vec semantics (uint16_t
length, unchecked pop_back, order-keeping erase).

- missing: the successor does not list the block as a predecessor. Copy fix
  only: pop_back drops the unrelated predecessor and a second removal
  underflows the length. One-edge fix: nothing is popped.
- duplicate: the block lists the same successor twice (discard early-exit).
  Both bodies must leave every edge removed exactly once.
"""
from pathlib import Path
import ast
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
COPY = ROOT / "tools/vk-h0/patch-mesa-aco-remove-succ.py"
ONE_EDGE = ROOT / "tools/vk-h0/patch-mesa-aco-remove-one-edge.py"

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
#include <cstring>
#include <iterator>
#include <vector>
#define ASSERTED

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
   void erase(const T* it) { std::move((T*)it + 1, end(), (T*)it); length--; }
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

static unsigned count(const Block::edge_vec& v, uint32_t x)
{
   return v.length > 64 ? 0 : std::count(v.begin(), v.end(), x);
}

static int check_lengths(Program& p)
{
   int bad = 0;
   for (auto& b : p.blocks)
      if (b.linear_preds.length > 8 || b.linear_succs.length > 8) {
         printf("block %u length underflow preds=%u succs=%u\n", b.index, b.linear_preds.length,
                b.linear_succs.length);
         bad++;
      }
   return bad;
}

static int missing()
{
   /* 0 -> 1 -> {2, 3}; 3 lists only 6 as predecessor (edge 1 -> 3 already
    * gone on that side). Removing 0 -> 1 twice-visits nothing valid in 3. */
   Program p;
   p.blocks.resize(7);
   for (uint32_t i = 0; i < 7; i++)
      p.blocks[i].index = i;
   p.blocks[0].linear_succs.push_back(1); p.blocks[1].linear_preds.push_back(0);
   p.blocks[1].linear_succs.push_back(2); p.blocks[2].linear_preds.push_back(1);
   p.blocks[1].linear_succs.push_back(3);
   p.blocks[2].linear_preds.push_back(5); p.blocks[5].linear_succs.push_back(2);
   p.blocks[3].linear_preds.push_back(6); p.blocks[6].linear_succs.push_back(3);
   p.blocks[1].instructions = {1};
   branch_ctx ctx{&p};
   remove_linear_successor(ctx, p.blocks[0], 1);
   remove_linear_successor(ctx, p.blocks[6], 3);
   remove_linear_successor(ctx, p.blocks[6], 3); /* edge already gone */
   int bad = check_lengths(p);
   if (!bad && count(p.blocks[2].linear_preds, 5) != 1) { puts("missing: 2 lost predecessor 5"); bad++; }
   if (!bad && count(p.blocks[2].linear_preds, 1) != 0) { puts("missing: 2 keeps 1"); bad++; }
   if (!bad && p.blocks[1].linear_succs.length != 0) { puts("missing: 1 keeps successors"); bad++; }
   printf("missing %s\n", bad ? "CORRUPT" : "CONSISTENT");
   return bad;
}

static int duplicate()
{
   /* 0 -> 1 -> {2, 4, 4}: 4 is the discard early-exit, listed twice, and
    * lists 1 twice. 2 and 4 stay reachable from 5 and 6. */
   Program p;
   p.blocks.resize(7);
   for (uint32_t i = 0; i < 7; i++)
      p.blocks[i].index = i;
   auto edge = [&](uint32_t a, uint32_t b) {
      p.blocks[a].linear_succs.push_back(b);
      p.blocks[b].linear_preds.push_back(a);
   };
   edge(0, 1); edge(1, 2); edge(1, 4); edge(1, 4); edge(5, 2); edge(6, 4);
   p.blocks[1].instructions = {1};
   branch_ctx ctx{&p};
   remove_linear_successor(ctx, p.blocks[0], 1);
   int bad = check_lengths(p);
   if (!bad && (count(p.blocks[4].linear_preds, 1) || count(p.blocks[2].linear_preds, 1))) {
      puts("duplicate: unreachable 1 still a predecessor"); bad++;
   }
   if (!bad && (count(p.blocks[4].linear_preds, 6) != 1 || count(p.blocks[2].linear_preds, 5) != 1)) {
      puts("duplicate: unrelated predecessor removed"); bad++;
   }
   if (!bad && p.blocks[1].linear_succs.length != 0) { puts("duplicate: 1 keeps successors"); bad++; }
   printf("duplicate %s\n", bad ? "CORRUPT" : "CONSISTENT");
   return bad;
}

int main(int argc, char** argv)
{
   int bad = strcmp(argv[1], "missing") == 0 ? missing() : duplicate();
   return bad ? 1 : 0;
}
'''


def patch_strings(path):
    tree = ast.parse(path.read_text())
    values = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            if node.targets[0].id in ("old", "new") and isinstance(node.value, ast.Constant):
                values[node.targets[0].id] = node.value.value
    assert set(values) == {"old", "new"}, f"{path.name}: old/new strings not found"
    return values["old"], values["new"]


def apply(body, path):
    old, new = patch_strings(path)
    assert body.count(old) == 1, f"{path.name} does not match the body"
    return body.replace(old, new)


def build(body, tmp, name):
    source = Path(tmp) / f"{name}.cpp"
    binary = Path(tmp) / name
    source.write_text(HARNESS.replace("BODY", body))
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    subprocess.run([*cxx, "-std=c++17", "-O1", "-DNDEBUG", "-o", str(binary), str(source)], check=True)
    return binary


def run(binary, case):
    result = subprocess.run([str(binary), case], capture_output=True, text=True)
    return result.returncode, result.stdout.strip().replace("\n", "; ")


def main():
    copy_only = apply(UPSTREAM, COPY)
    fixed = apply(copy_only, ONE_EDGE)
    with tempfile.TemporaryDirectory() as tmp:
        before = build(copy_only, tmp, "copy_only")
        after = build(fixed, tmp, "one_edge")
        rc, out = run(before, "missing")
        # the underflowed length makes the next std::remove walk past the edge storage: CORRUPT or SIGSEGV
        print("copy fix only, missing:", out or f"killed by signal {-rc}" if rc < 0 else out)
        assert rc != 0, "copy-only body no longer reproduces the missing-edge corruption"
        for case in ("missing", "duplicate"):
            rc, out = run(after, case)
            print(f"one-edge fix, {case}:", out)
            assert rc == 0 and "CONSISTENT" in out, f"one-edge body inconsistent for {case}"
    print("ok")


if __name__ == "__main__":
    main()
