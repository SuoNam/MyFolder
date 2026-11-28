import { readFileSync } from 'node:fs'
import assert from 'node:assert/strict'
import test from 'node:test'
import ts from 'typescript'

const source = readFileSync(new URL('../src/lib/reportFreshness.ts', import.meta.url), 'utf8')
const { outputText } = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ESNext } })
const { resourceFreshness } = await import('data:text/javascript;base64,' + Buffer.from(outputText).toString('base64'))
const start = Date.parse('2026-11-22T08:00:00Z')
const at = seconds => new Date(start + seconds * 1000).toISOString()
const sample = (seconds, ttlMs = 15000) => ({ state: 'AVAILABLE', observedAt: at(seconds), ttlMs })

test('bridges the old 15-second TTL and clock skew using the server receipt', () => {
  const state = resourceFreshness(sample(-120), at(-118), at(0))
  assert.equal(state.windowMs, 60000)
  assert.equal(state.deadline, start + 58000)
})

test('a newer report without a new sample does not postpone expiry', () => {
  const first = resourceFreshness(sample(0), at(1), at(2))
  const repeated = resourceFreshness(sample(0), at(30), at(35), first)
  assert.equal(repeated.deadline, first.deadline)
  assert.ok(resourceFreshness(sample(31), at(32), at(35), repeated).deadline > first.deadline)
})

test('respects longer configured TTLs and does not treat missing samples as fresh', () => {
  assert.equal(resourceFreshness(sample(0, 180000), at(0), at(0)).windowMs, 180000)
  assert.equal(resourceFreshness({ ...sample(0), state: 'UNKNOWN' }, at(0), at(0)), undefined)
  assert.equal(resourceFreshness(sample(120), at(0), at(0)), undefined)
})
