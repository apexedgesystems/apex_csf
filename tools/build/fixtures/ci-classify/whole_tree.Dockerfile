# Not an image anyone builds: an image that copies the whole repository, for
# the cases in cases.txt that name this file as the gate image.
FROM scratch AS tier
COPY . /src/
# The tools that read every Dockerfile in the tree hold this one to the rules
# for an image, among them a user other than root.
USER 65534:65534
