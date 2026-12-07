# Real RISC-V Board Benchmark (needed for paper calibration)

Goal: measure real local-LLM numbers and compare to the roofline model.

## Run (on a RISC-V board with llama.cpp)
```bash
# Example (adjust model/path/threads)
./llama-bench -m models/llama-3.2-1b-instruct-q4_k_m.gguf -p 128 -n 128 -t 4
./llama-bench -m models/llama-3.2-3b-instruct-q4_k_m.gguf -p 128 -n 128 -t 4
./llama-bench -m models/Meta-Llama-3.1-8B-Instruct-Q4_K_M.gguf -p 128 -n 128 -t 4
```

## Record
- board / CPU / RAM / memory BW (if known)
- model, quant, params
- prompt tokens, generated tokens
- pp tok/s, tg tok/s
- power (watts) if measurable
- context length

## Compare to model
`tok/s ~= usable_BW / (weight_bytes + KV_read + KV_write)`

Report **measured vs predicted** and the error. This is the "real number" Sviatoslav asked for.
