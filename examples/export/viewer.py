import matplotlib.pyplot as plt
from cotocoa import Context

with Context("viewer") as ctx:
    for message in ctx.receive():
        with message:
            if message.port == "slice":
                plt.imsave(f"slice_{message.step:04d}.png", message.array.T, origin="lower")
            else:
                print(message.step, message.array[0])
