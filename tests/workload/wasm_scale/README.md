# Aiwnios Wasm guest-core scaling
Run the same CPU-bound HolyC work on 1, 2, 4, 8, 16, and 32 guest cores. Each process warms the JobQue worker path, then times three fixed-size rounds inside the guest, excluding Node boot and parsing. The validator checks the guest core count, every core's work quota, and an independently calculated checksum.

Use matched backend sites: identical runtime JS/Wasm and assets, separately built MIR and strict AIR HCRT images. The MIR trial uses the default JIT; the AIR trial requests strict AIR. Do not mix this throughput fixture with an in-game rendering or latency benchmark.

```sh
python3 tests/workload/wasm_scale/run.py --node node \
  --harness wasm/node_harness.js --air /path/to/air-site --mir /path/to/mir-site \
  --out /tmp/worker-scale --cores 1 2 4 --repeats 2
```

The runner pins Node and its workers to a subset of the current Linux CPU affinity. For a physical-core comparison request one thread per core from the scheduler. `--cores` sets the guest-visible count, including core 0 (main/UI), not just the number of background workers. The dedicated clock thread is not a guest core.

For FEP, submit `fep.slurm` from a directory containing `payload.tar` with `run.py`, `worker_scale.HC`, `node`, `node_harness.js`, `manifest.sha256`, the AIR and Aiwnios revision files (`air-revision`, `aiwnios-revision`), and matching `air/` and `mir/` site directories. Relative links into a common directory are fine. Create the manifest before adding the manifest itself. The job drops unverified samples rather than including them in speedups. Keep `samples.jsonl`, host topology, and failed logs.
