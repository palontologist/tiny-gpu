package chipyard.harness

import org.chipsalliance.cde.config.{Config}

class DecodeKvHarnessConfig extends Config(
  new chipyard.config.WithDecodeKv ++
  new chipyard.config.WithNoDebug ++
  new chipyard.RocketConfig)
