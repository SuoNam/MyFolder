export const RESOURCE_MODULES = ['resources', 'network'] as const

export interface ResourceFreshness {
  sample: string
  deadline: number
  windowMs: number
}

// Compare timestamps recorded on the same device before mapping to server time.
// Browser polling and reports that only update other modules do not extend a sample.
export function resourceFreshness(
  module: { state: string; observedAt: string; ttlMs: number } | undefined,
  generatedAt: string,
  receivedAt: string,
  previous?: ResourceFreshness,
): ResourceFreshness | undefined {
  if (!module || module.state === 'UNKNOWN') return
  const observed = Date.parse(module.observedAt)
  const generated = Date.parse(generatedAt)
  const received = Date.parse(receivedAt)
  if (![observed, generated, received].every(Number.isFinite) || observed > generated + 60_000) return
  const windowMs = Math.max(60_000, module.ttlMs)
  if (previous?.sample === module.observedAt) {
    return { sample: previous.sample, deadline: previous.deadline + windowMs - previous.windowMs, windowMs }
  }
  return { sample: module.observedAt, deadline: received + windowMs - Math.max(0, generated - observed), windowMs }
}
