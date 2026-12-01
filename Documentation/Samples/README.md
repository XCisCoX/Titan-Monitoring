The included ETL is the 7,403-byte Microsoft PerfView regression fixture
[SelfDescribingSingleEvent.etl](https://github.com/microsoft/perfview/blob/80dad7990243ce6b84d9a317e943c518032655cc/src/TraceEvent/TraceEvent.Tests/inputs/Regression/SelfDescribingSingleEvent.etl).
It is redistributed under the accompanying PerfView MIT license.
Its SHA-256 is `4c312c63c7d366e12b908c49769943886c017497183733bc2c93b8d80e932c7c`.
This recording exercises QPC normalization and generic provider headers. It contains no scheduler intervals.

From a shell with permission to control system ETW sessions, start
`TitanCLI --mode balanced --stacks --sdk --seconds 20 --record sample.etl`.
In a second shell run `TitanBenchmark new-scratch-file.bin`. The benchmark creates a new scratch
file and deletes it on close. Use `TitanCLI --input sample.etl` or open the recording in the dashboard.

