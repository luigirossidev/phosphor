# training_parameters.yaml: the notebook's settings, two positive sets (Hey KITT, Ciao KITT) at equal weight and the
# look-alike phrases as an extra negative set with a higher penalty. Clip 1500 ms: "Ciao, Kittt" at the slowest speed.
import yaml
W = '/Volumes/1TB_Samsung/wakeword-kitt'
N = f'{W}/data/negative_datasets'
def feat(d, sw, pw, truth, trunc):
    return {"features_dir": d, "sampling_weight": sw, "penalty_weight": pw, "truth": truth,
            "truncation_strategy": trunc, "type": "mmap"}
config = {
    "window_step_ms": 10,
    "train_dir": f"{W}/trained/kitt",
    "features": [
        feat(f"{W}/features/pos_hey", 1.0, 1.0, True, "truncate_start"),
        feat(f"{W}/features/pos_ciao", 1.0, 1.0, True, "truncate_start"),
        feat(f"{W}/features/pos_user", 1.0, 1.0, True, "truncate_start"),     # your own voice: 60 clips, each augmented 25 times
        feat(f"{W}/features/neg_adv", 3.0, 2.0, False, "truncate_start"),
        feat(f"{W}/features/neg_printer", 1.0, 1.0, False, "random"),     # the room: the 3D printer alone
        feat(f"{N}/speech", 10.0, 1.0, False, "random"),
        feat(f"{N}/dinner_party", 10.0, 1.0, False, "random"),
        feat(f"{N}/no_speech", 5.0, 1.0, False, "random"),
        feat(f"{N}/dinner_party_eval", 0.0, 1.0, False, "split"),
    ],
    "training_steps": [20000, 10000],
    "positive_class_weight": [1, 1],
    "negative_class_weight": [20, 20],
    "learning_rates": [0.001, 0.0002],
    "batch_size": 128,
    "time_mask_max_size": [0, 0], "time_mask_count": [0, 0], "freq_mask_max_size": [0, 0], "freq_mask_count": [0, 0],
    "eval_step_interval": 500,
    "clip_duration_ms": 1500,
    "target_minimization": 0.9,
    "minimization_metric": None,
    "maximization_metric": "average_viable_recall",
}
yaml.dump(config, open(f"{W}/training_parameters.yaml", "w"))
