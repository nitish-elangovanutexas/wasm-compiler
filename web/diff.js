// A line diff for showing what an optimization pass changed.

// IR values are numbered in order, so deleting one renumbers all that follow.
// Comparing lines without the numbers keeps those lines unchanged.
const key = (line) => line.replace(/%\d+/g, '%').replace(/\bb\d+/g, 'b');

// Returns [{text, kind: 'same' | 'added' | 'removed'}], or null if the inputs
// are too large to compare.
export function diffLines(before, after) {
  const a = before.split('\n');
  const b = after.split('\n');
  let start = 0;
  while (start < a.length && start < b.length && key(a[start]) === key(b[start])) {
    ++start;
  }
  let endA = a.length;
  let endB = b.length;
  while (endA > start && endB > start && key(a[endA - 1]) === key(b[endB - 1])) {
    --endA;
    --endB;
  }
  const n = endA - start;
  const m = endB - start;
  if (n * m > 4e6) return null;

  // Longest common subsequence of the middle, filled from the end.
  const keysA = a.slice(start, endA).map(key);
  const keysB = b.slice(start, endB).map(key);
  const length = Array.from({ length: n + 1 }, () => new Int32Array(m + 1));
  for (let i = n - 1; i >= 0; --i) {
    for (let j = m - 1; j >= 0; --j) {
      length[i][j] = keysA[i] === keysB[j]
          ? length[i + 1][j + 1] + 1
          : Math.max(length[i + 1][j], length[i][j + 1]);
    }
  }

  const out = b.slice(0, start).map((text) => ({ text, kind: 'same' }));
  let i = 0;
  let j = 0;
  while (i < n || j < m) {
    if (i < n && j < m && keysA[i] === keysB[j]) {
      out.push({ text: b[start + j], kind: 'same' });
      ++i;
      ++j;
    } else if (i < n && (j === m || length[i + 1][j] >= length[i][j + 1])) {
      out.push({ text: a[start + i++], kind: 'removed' });
    } else {
      out.push({ text: b[start + j++], kind: 'added' });
    }
  }
  for (const text of b.slice(endB)) out.push({ text, kind: 'same' });
  return out;
}
