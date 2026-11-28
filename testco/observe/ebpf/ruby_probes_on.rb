# Ruby 3.2 fires its method__entry / method__return probes (USDT) for Ruby methods only while a call
# hook is enabled; this enables one that does nothing, so the kernel observer (usdt_calls.bt) sees
# every Ruby method call. Load it with RUBYOPT=-r<this file>: no change to the program itself.
TracePoint.new(:call, :return) {}.enable
