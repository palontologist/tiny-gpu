package chipyard

import org.chipsalliance.cde.config.{Config}

class DecodeKvRocketConfig extends Config(
  new chipyard.example.WithDecodeKv(useAXI4=false) ++
  new freechips.rocketchip.rocket.WithNHugeCores(1) ++
  new freechips.rocketchip.subsystem.WithoutTLMonitors ++
  new chipyard.config.AbstractConfig)
