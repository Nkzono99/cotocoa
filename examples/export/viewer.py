import cotocoa
import matplotlib.pyplot as plt

app = cotocoa.App("viewer")


@app.each("slice")
def draw(frame):
    plt.imsave(f"slice_{frame.step:04d}.png", frame.array.T, origin="lower")


@app.each("peak")
def show(frame):
    print(frame.step, frame.array[0])


app.run()
